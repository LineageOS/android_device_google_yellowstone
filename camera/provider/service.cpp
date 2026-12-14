/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.camera.provider@2.4-service.yellowstone"

#include <android/hardware/camera/provider/2.4/ICameraProvider.h>
#include <hidl/LegacySupport.h>
#include <log/log.h>

using android::hardware::camera::provider::V2_4::ICameraProvider;
using android::hardware::defaultPassthroughServiceImplementation;

// The stock service puts libbinder on /dev/vndbinder. The KitKat camera
// stack reads the gyro through SensorManager, which only exists on
// /dev/binder, and blocks the HAL retrying the lookup; this device has no
// vendor/system split to keep, so leave libbinder on its default driver.
int main() {
    ALOGI("Camera provider service is starting.");
    return defaultPassthroughServiceImplementation<ICameraProvider>("legacy/0", /*maxThreads*/ 6);
}
