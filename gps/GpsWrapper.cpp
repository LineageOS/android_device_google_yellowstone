/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * GPS HAL for yellowstone: runs the stock Broadcom HAL, gps.brcm.
 *
 * The Broadcom HAL passes NMEA lengths that don't always end at the
 * sentence's NUL, and the GNSS impl aborts unless they do, so hand the impl
 * a copy of each sentence that ends there. Everything else goes straight to
 * the Broadcom HAL.
 */

#define LOG_TAG "GpsWrapper"

#include <dlfcn.h>
#include <errno.h>
#include <string.h>

#include <algorithm>
#include <string>

#include <hardware/gps.h>
#include <hardware/hardware.h>
#include <log/log.h>

namespace {

constexpr const char* kVendorHal = "/vendor/lib/hw/gps.brcm.so";

struct WrapperDevice {
    gps_device_t base;
    gps_device_t* vendor;
};

const GpsInterface* gVendorInterface;
GpsInterface gInterface;
GpsCallbacks gCallbacks;
gps_nmea_callback gNmeaCb;

void nmeaCb(GpsUtcTime timestamp, const char* nmea, int length) {
    std::string sentence(nmea, strnlen(nmea, length));
    gNmeaCb(timestamp, sentence.c_str(), sentence.size());
}

int init(GpsCallbacks* callbacks) {
    gCallbacks = *callbacks;
    gNmeaCb = callbacks->nmea_cb;
    if (gNmeaCb != nullptr) {
        gCallbacks.nmea_cb = nmeaCb;
    }
    return gVendorInterface->init(&gCallbacks);
}

const GpsInterface* getGpsInterface(gps_device_t* dev) {
    if (gVendorInterface == nullptr) {
        gps_device_t* vendor = reinterpret_cast<WrapperDevice*>(dev)->vendor;
        gVendorInterface = vendor->get_gps_interface(vendor);
        if (gVendorInterface == nullptr) {
            return nullptr;
        }
        memcpy(&gInterface, gVendorInterface,
               std::min(gVendorInterface->size, sizeof(gInterface)));
        gInterface.init = init;
    }
    return &gInterface;
}

int closeDevice(hw_device_t* dev) {
    auto* wrapper = reinterpret_cast<WrapperDevice*>(dev);
    int ret = wrapper->vendor->common.close(&wrapper->vendor->common);
    delete wrapper;
    return ret;
}

int openDevice(const hw_module_t* module, const char* id, hw_device_t** device) {
    void* handle = dlopen(kVendorHal, RTLD_NOW);
    if (handle == nullptr) {
        ALOGE("Cannot load %s: %s", kVendorHal, dlerror());
        return -EINVAL;
    }

    auto* vendorModule = static_cast<hw_module_t*>(dlsym(handle, HAL_MODULE_INFO_SYM_AS_STR));
    if (vendorModule == nullptr) {
        ALOGE("%s has no module info", kVendorHal);
        dlclose(handle);
        return -EINVAL;
    }
    vendorModule->dso = handle;

    hw_device_t* vendorDevice;
    int ret = vendorModule->methods->open(vendorModule, id, &vendorDevice);
    if (ret != 0) {
        ALOGE("Cannot open %s: %d", kVendorHal, ret);
        return ret;
    }

    auto* wrapper = new WrapperDevice{};
    wrapper->base.common = *vendorDevice;
    wrapper->base.common.module = const_cast<hw_module_t*>(module);
    wrapper->base.common.close = closeDevice;
    wrapper->base.get_gps_interface = getGpsInterface;
    wrapper->vendor = reinterpret_cast<gps_device_t*>(vendorDevice);
    *device = &wrapper->base.common;
    return 0;
}

hw_module_methods_t gMethods = {
    .open = openDevice,
};

}  // anonymous namespace

hw_module_t HAL_MODULE_INFO_SYM __attribute__((visibility("default"))) = {
    .tag = HARDWARE_MODULE_TAG,
    .module_api_version = HARDWARE_MODULE_API_VERSION(1, 0),
    .hal_api_version = HARDWARE_HAL_API_VERSION,
    .id = GPS_HARDWARE_MODULE_ID,
    .name = "yellowstone GPS HAL",
    .author = "The LineageOS Project",
    .methods = &gMethods,
};
