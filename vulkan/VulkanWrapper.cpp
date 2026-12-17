/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "VulkanWrapper"

#include <dlfcn.h>
#include <errno.h>
#include <string.h>

#include <hardware/hwvulkan.h>
#include <log/log.h>

/*
 * The stock driver is a Vulkan 1.0 shim whose vkGetInstanceProcAddr reads the
 * instance for every name but one, so it crashes when the loader asks for
 * vkEnumerateInstanceVersion before any instance exists. Load it from here and
 * answer the instance-less lookups ourselves; everything else goes through.
 */

namespace {

constexpr char kDriverPath[] = "/vendor/lib/hw/vulkan.tegra.so";

hwvulkan_device_t gDevice;
hw_device_t* gStockDevice;
PFN_vkGetInstanceProcAddr gStockGetInstanceProcAddr;

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance,
                                                             const char* name) {
    if (instance != VK_NULL_HANDLE) {
        return gStockGetInstanceProcAddr(instance, name);
    }

    if (!strcmp(name, "vkCreateInstance")) {
        return reinterpret_cast<PFN_vkVoidFunction>(gDevice.CreateInstance);
    }
    if (!strcmp(name, "vkEnumerateInstanceExtensionProperties")) {
        return reinterpret_cast<PFN_vkVoidFunction>(gDevice.EnumerateInstanceExtensionProperties);
    }
    if (!strcmp(name, "vkGetInstanceProcAddr")) {
        return reinterpret_cast<PFN_vkVoidFunction>(GetInstanceProcAddr);
    }

    // Unknown to a 1.0 driver, vkEnumerateInstanceVersion included: the
    // loader then treats the driver as Vulkan 1.0.
    return nullptr;
}

int CloseDevice(hw_device_t*) {
    return gStockDevice->close(gStockDevice);
}

int OpenDevice(const hw_module_t*, const char* id, hw_device_t** device) {
    if (strcmp(id, HWVULKAN_DEVICE_0)) {
        return -ENOENT;
    }

    void* handle = dlopen(kDriverPath, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        ALOGE("Failed to load %s: %s", kDriverPath, dlerror());
        return -ENOENT;
    }

    auto* module = static_cast<hw_module_t*>(dlsym(handle, HAL_MODULE_INFO_SYM_AS_STR));
    if (!module) {
        ALOGE("No HAL module info in %s", kDriverPath);
        dlclose(handle);
        return -ENOENT;
    }

    int ret = module->methods->open(module, id, &gStockDevice);
    if (ret) {
        ALOGE("Failed to open the stock Vulkan device: %d", ret);
        return ret;
    }

    auto* stock = reinterpret_cast<hwvulkan_device_t*>(gStockDevice);
    gDevice = *stock;
    gDevice.common.close = CloseDevice;
    gStockGetInstanceProcAddr = stock->GetInstanceProcAddr;
    gDevice.GetInstanceProcAddr = GetInstanceProcAddr;

    *device = &gDevice.common;
    return 0;
}

hw_module_methods_t gModuleMethods = {
    .open = OpenDevice,
};

}  // namespace

__attribute__((visibility("default"))) hwvulkan_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = HWVULKAN_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = HWVULKAN_HARDWARE_MODULE_ID,
        .name = "Yellowstone Vulkan wrapper",
        .author = "The LineageOS Project",
        .methods = &gModuleMethods,
    },
};
