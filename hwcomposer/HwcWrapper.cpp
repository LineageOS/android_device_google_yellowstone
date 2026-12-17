/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "HwcWrapper"

#include <dlfcn.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <EGL/egl.h>
#include <hardware/hardware.h>
#include <hardware/hwcomposer.h>
#include <log/log.h>

/*
 * NVIDIA's HWC1 never closes the framebuffer target's acquire fence in
 * set(), although HWC1 hands ownership of every acquireFenceFd to the
 * HWC. SurfaceFlinger leaks one fence per GLES-composed frame until it
 * runs out of file descriptors. Wrap the stock module and close that
 * fence once set() returns.
 *
 * It also leaves its composition context current on whichever composer
 * binder thread called set(), so the next set() on another thread fails
 * to make it current and drops the frame. Release it after each set().
 */

namespace {

constexpr char TEGRA_HWC_PATH[] = "/vendor/lib/hw/hwcomposer.tegra.so";

struct WrapperDevice {
    hwc_composer_device_1_t base;  // must stay first
    hwc_composer_device_1_t* real;
};

hwc_composer_device_1_t* real(hwc_composer_device_1_t* dev) {
    return reinterpret_cast<WrapperDevice*>(dev)->real;
}

int wrapPrepare(hwc_composer_device_1_t* dev, size_t numDisplays,
                hwc_display_contents_1_t** displays) {
    return real(dev)->prepare(real(dev), numDisplays, displays);
}

int wrapSet(hwc_composer_device_1_t* dev, size_t numDisplays,
            hwc_display_contents_1_t** displays) {
    int ret = real(dev)->set(real(dev), numDisplays, displays);

    EGLDisplay eglDisplay = eglGetCurrentDisplay();
    if (eglDisplay != EGL_NO_DISPLAY) {
        eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }

    for (size_t i = 0; i < numDisplays; i++) {
        hwc_display_contents_1_t* contents = displays[i];
        if (contents == nullptr || contents->numHwLayers == 0) {
            continue;
        }

        hwc_layer_1_t& target = contents->hwLayers[contents->numHwLayers - 1];
        if (target.compositionType == HWC_FRAMEBUFFER_TARGET && target.acquireFenceFd >= 0) {
            close(target.acquireFenceFd);
            target.acquireFenceFd = -1;
        }
    }

    return ret;
}

int wrapEventControl(hwc_composer_device_1_t* dev, int disp, int event, int enabled) {
    return real(dev)->eventControl(real(dev), disp, event, enabled);
}

// blank() and setPowerMode() share a slot and a signature.
int wrapSetPowerMode(hwc_composer_device_1_t* dev, int disp, int mode) {
    return real(dev)->setPowerMode(real(dev), disp, mode);
}

int wrapQuery(hwc_composer_device_1_t* dev, int what, int* value) {
    return real(dev)->query(real(dev), what, value);
}

void wrapRegisterProcs(hwc_composer_device_1_t* dev, hwc_procs_t const* procs) {
    real(dev)->registerProcs(real(dev), procs);
}

void wrapDump(hwc_composer_device_1_t* dev, char* buff, int buffLen) {
    real(dev)->dump(real(dev), buff, buffLen);
}

int wrapGetDisplayConfigs(hwc_composer_device_1_t* dev, int disp, uint32_t* configs,
                          size_t* numConfigs) {
    return real(dev)->getDisplayConfigs(real(dev), disp, configs, numConfigs);
}

int wrapGetDisplayAttributes(hwc_composer_device_1_t* dev, int disp, uint32_t config,
                             const uint32_t* attributes, int32_t* values) {
    return real(dev)->getDisplayAttributes(real(dev), disp, config, attributes, values);
}

int wrapGetActiveConfig(hwc_composer_device_1_t* dev, int disp) {
    return real(dev)->getActiveConfig(real(dev), disp);
}

int wrapSetActiveConfig(hwc_composer_device_1_t* dev, int disp, int index) {
    return real(dev)->setActiveConfig(real(dev), disp, index);
}

int wrapSetCursorPositionAsync(hwc_composer_device_1_t* dev, int disp, int x, int y) {
    return real(dev)->setCursorPositionAsync(real(dev), disp, x, y);
}

int wrapClose(hw_device_t* device) {
    auto* wrapper = reinterpret_cast<WrapperDevice*>(device);
    int ret = wrapper->real->common.close(&wrapper->real->common);
    free(wrapper);
    return ret;
}

int wrapOpen(const hw_module_t* module, const char* name, hw_device_t** device) {
    if (strcmp(name, HWC_HARDWARE_COMPOSER) != 0) {
        return -EINVAL;
    }

    void* handle = dlopen(TEGRA_HWC_PATH, RTLD_NOW);
    if (handle == nullptr) {
        ALOGE("%s: cannot load %s: %s", __func__, TEGRA_HWC_PATH, dlerror());
        return -ENOENT;
    }

    auto* realModule = static_cast<hw_module_t*>(dlsym(handle, HAL_MODULE_INFO_SYM_AS_STR));
    if (realModule == nullptr) {
        ALOGE("%s: no module info in %s", __func__, TEGRA_HWC_PATH);
        dlclose(handle);
        return -EINVAL;
    }
    realModule->dso = handle;

    hw_device_t* realDevice;
    int ret = realModule->methods->open(realModule, name, &realDevice);
    if (ret != 0) {
        ALOGE("%s: cannot open hwcomposer.tegra: %d", __func__, ret);
        return ret;
    }

    auto* realHwc = reinterpret_cast<hwc_composer_device_1_t*>(realDevice);
    auto* wrapper = static_cast<WrapperDevice*>(calloc(1, sizeof(WrapperDevice)));
    if (wrapper == nullptr) {
        realDevice->close(realDevice);
        return -ENOMEM;
    }

    wrapper->real = realHwc;
    hwc_composer_device_1_t& dev = wrapper->base;
    dev.common = realHwc->common;
    dev.common.module = const_cast<hw_module_t*>(module);
    dev.common.close = wrapClose;

#define WRAP(field, fn) dev.field = realHwc->field ? fn : nullptr
    WRAP(prepare, wrapPrepare);
    WRAP(set, wrapSet);
    WRAP(eventControl, wrapEventControl);
    WRAP(setPowerMode, wrapSetPowerMode);
    WRAP(query, wrapQuery);
    WRAP(registerProcs, wrapRegisterProcs);
    WRAP(dump, wrapDump);
    WRAP(getDisplayConfigs, wrapGetDisplayConfigs);
    WRAP(getDisplayAttributes, wrapGetDisplayAttributes);
    WRAP(getActiveConfig, wrapGetActiveConfig);
    WRAP(setActiveConfig, wrapSetActiveConfig);
    WRAP(setCursorPositionAsync, wrapSetCursorPositionAsync);
#undef WRAP

    *device = &dev.common;
    return 0;
}

hw_module_methods_t gMethods = {
    .open = wrapOpen,
};

}  // namespace

hwc_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = HWC_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = HWC_HARDWARE_MODULE_ID,
        .name = "Yellowstone hwcomposer wrapper",
        .author = "The LineageOS Project",
        .methods = &gMethods,
    },
};
