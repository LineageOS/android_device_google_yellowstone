/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.graphics.composer@2.1-service.yellowstone"

#include <errno.h>
#include <sched.h>

#include <android/hardware/graphics/composer/2.1/IComposer.h>
#include <binder/ProcessState.h>
#include <composer-hal/2.1/Composer.h>
#include <composer-passthrough/2.1/HwcHal.h>
#include <hardware/hardware.h>
#include <hardware/hwcomposer.h>
#include <hidl/LegacySupport.h>
#include <hwc2on1adapter/HWC2On1Adapter.h>
#include <log/log.h>

/*
 * The stock service wraps HWC1 devices in the platform HWC2On1Adapter,
 * which prepares and sets every display at once. SurfaceFlinger validates
 * and presents one display at a time, so with HDMI attached most presents
 * fail as not validated and the internal panel flickers. Load our HWC1
 * module through a copy of the adapter that works one display at a time.
 */

using android::HWC2On1Adapter;
using android::hardware::graphics::composer::V2_1::IComposer;
using android::hardware::graphics::composer::V2_1::hal::Composer;
using android::hardware::graphics::composer::V2_1::passthrough::HwcHal;

static IComposer* loadComposer() {
    const hw_module_t* module;
    int error = hw_get_module(HWC_HARDWARE_MODULE_ID, &module);
    if (error) {
        ALOGE("failed to get hwcomposer module: %s", strerror(-error));
        return nullptr;
    }

    hw_device_t* device;
    error = module->methods->open(module, HWC_HARDWARE_COMPOSER, &device);
    if (error) {
        ALOGE("failed to open hwcomposer device: %s", strerror(-error));
        return nullptr;
    }

    auto* adapter = new HWC2On1Adapter(reinterpret_cast<hwc_composer_device_1*>(device));
    auto hal = std::make_unique<HwcHal>();
    // HWC1 present fences are not reliable, as for the stock adapter path.
    if (!hal->initWithDevice(adapter, false)) {
        return nullptr;
    }

    return Composer::create(std::move(hal)).release();
}

int main() {
    // the conventional HAL might start binder services
    android::ProcessState::initWithDriver("/dev/vndbinder");
    android::ProcessState::self()->setThreadPoolMaxThreadCount(4);
    android::ProcessState::self()->startThreadPool();

    // same as SF main thread
    struct sched_param param = {0};
    param.sched_priority = 2;
    if (sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &param) != 0) {
        ALOGE("Couldn't set SCHED_FIFO: %d", errno);
    }

    android::hardware::configureRpcThreadpool(4, true /* will join */);

    android::sp<IComposer> composer = loadComposer();
    if (composer == nullptr) {
        return 1;
    }
    if (composer->registerAsService() != android::NO_ERROR) {
        ALOGE("failed to register service");
        return 1;
    }

    android::hardware::joinRpcThreadpool();

    ALOGE("service is terminating");
    return 1;
}
