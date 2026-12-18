/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "HwcWrapper"

#include <dlfcn.h>
#include <errno.h>
#include <mutex>
#include <vector>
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
 *
 * For HDMI it lists every refresh rate the TV offers, and on each screen-on
 * DisplayModeDirector takes the first mode of the right size within its
 * 60 Hz cap, in no useful order, so the TV often drops to 30 Hz. Offer
 * only the best rate up to 60 Hz for each external display resolution.
 */

namespace {

constexpr char TEGRA_HWC_PATH[] = "/vendor/lib/hw/hwcomposer.tegra.so";

constexpr float MAX_EXTERNAL_HZ = 60.5f;

struct WrapperDevice {
    hwc_composer_device_1_t base;  // must stay first
    hwc_composer_device_1_t* real;
    std::mutex lock;
    // For each external config we expose, its index and handle in the real
    // list. HWC2On1Adapter uses config handles as indices, so ours are both.
    std::vector<int> externalMap;
    std::vector<uint32_t> externalHandles;
};

WrapperDevice* wrapper(hwc_composer_device_1_t* dev) {
    return reinterpret_cast<WrapperDevice*>(dev);
}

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
    if (disp != HWC_DISPLAY_EXTERNAL) {
        return real(dev)->getDisplayConfigs(real(dev), disp, configs, numConfigs);
    }

    uint32_t all[128];
    size_t numAll = sizeof(all) / sizeof(all[0]);
    int ret = real(dev)->getDisplayConfigs(real(dev), disp, all, &numAll);
    if (ret != 0) {
        return ret;
    }

    struct Mode {
        int32_t width, height;
        float hz;
    };
    std::vector<Mode> modes(numAll);
    const uint32_t attrs[] = {HWC_DISPLAY_WIDTH, HWC_DISPLAY_HEIGHT, HWC_DISPLAY_VSYNC_PERIOD,
                              HWC_DISPLAY_NO_ATTRIBUTE};
    for (size_t i = 0; i < numAll; i++) {
        int32_t values[3] = {};
        real(dev)->getDisplayAttributes(real(dev), disp, all[i], attrs, values);
        modes[i] = {values[0], values[1], values[2] > 0 ? 1e9f / values[2] : 0.0f};
    }

    std::vector<int> map;
    for (size_t i = 0; i < numAll; i++) {
        bool better = false;
        for (size_t j = 0; j < numAll && modes[i].hz <= MAX_EXTERNAL_HZ; j++) {
            better = modes[j].width == modes[i].width && modes[j].height == modes[i].height &&
                     modes[j].hz <= MAX_EXTERNAL_HZ && modes[j].hz > modes[i].hz + 0.5f;
            if (better) break;
        }
        if (!better) {
            map.push_back(static_cast<int>(i));
        }
    }

    std::vector<uint32_t> handles;
    size_t n = 0;
    for (; n < map.size() && n < *numConfigs; n++) {
        configs[n] = static_cast<uint32_t>(n);
        handles.push_back(all[map[n]]);
    }
    map.resize(n);
    *numConfigs = n;

    std::lock_guard<std::mutex> guard(wrapper(dev)->lock);
    wrapper(dev)->externalMap = map;
    wrapper(dev)->externalHandles = handles;
    return 0;
}

int wrapGetDisplayAttributes(hwc_composer_device_1_t* dev, int disp, uint32_t config,
                             const uint32_t* attributes, int32_t* values) {
    if (disp == HWC_DISPLAY_EXTERNAL) {
        std::lock_guard<std::mutex> guard(wrapper(dev)->lock);
        const auto& handles = wrapper(dev)->externalHandles;
        if (config < handles.size()) {
            config = handles[config];
        }
    }
    return real(dev)->getDisplayAttributes(real(dev), disp, config, attributes, values);
}

int wrapGetActiveConfig(hwc_composer_device_1_t* dev, int disp) {
    int index = real(dev)->getActiveConfig(real(dev), disp);
    if (disp != HWC_DISPLAY_EXTERNAL || index < 0) {
        return index;
    }

    std::lock_guard<std::mutex> guard(wrapper(dev)->lock);
    const auto& map = wrapper(dev)->externalMap;
    if (map.empty()) {
        return index;
    }
    for (size_t i = 0; i < map.size(); i++) {
        if (map[i] == index) {
            return static_cast<int>(i);
        }
    }
    // The blob runs a mode we hide; let the caller choose one of ours.
    return -1;
}

int wrapSetActiveConfig(hwc_composer_device_1_t* dev, int disp, int index) {
    if (disp == HWC_DISPLAY_EXTERNAL) {
        std::lock_guard<std::mutex> guard(wrapper(dev)->lock);
        const auto& map = wrapper(dev)->externalMap;
        if (index >= 0 && static_cast<size_t>(index) < map.size()) {
            index = map[index];
        }
    }
    return real(dev)->setActiveConfig(real(dev), disp, index);
}

int wrapSetCursorPositionAsync(hwc_composer_device_1_t* dev, int disp, int x, int y) {
    return real(dev)->setCursorPositionAsync(real(dev), disp, x, y);
}

int wrapClose(hw_device_t* device) {
    auto* wrapper = reinterpret_cast<WrapperDevice*>(device);
    int ret = wrapper->real->common.close(&wrapper->real->common);
    delete wrapper;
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
    auto* wrapper = new WrapperDevice();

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
