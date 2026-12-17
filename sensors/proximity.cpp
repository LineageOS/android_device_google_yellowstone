/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "MultiHal"

#include "proximity.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <string>

#include <hardware/sensors.h>
#include <log/log.h>

/*
 * The IQS253 senses a hand or body near its pads, by the rear camera glass
 * on the top edge, and reports how many of its two channels see one: the
 * driver turns that into a distance of 0, 1 or 2 cm. One channel picks up
 * a hand anywhere on the tablet or the surface it lies on, so only both
 * count as near, and anything else as far.
 *
 * The kernel polls it on its own to drive the modem's SAR power back-off,
 * and every read of the raw value drives that the same way, so only read
 * it, and never write its enable, which would stop that polling.
 */

namespace {

constexpr char kIioDevices[] = "/sys/bus/iio/devices/";
constexpr char kName[] = "iqs253";
constexpr int kHandle = 1;
constexpr int kFar = 2;  // cm, the driver's maximum
constexpr int64_t kMinDelayNs = 100000000;      // 100 ms
constexpr int64_t kDefaultDelayNs = 200000000;  // 200 ms

std::string gRawPath;

pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t gCond;  // On CLOCK_MONOTONIC, set up by probe()
bool gEnabled;
bool gReportNext;
int gPendingFlushes;
int64_t gDelayNs = kDefaultDelayNs;

const struct sensor_t kSensor = {
    .name = "IQS253 Proximity Sensor",
    .vendor = "Azoteq",
    .version = 1,
    .handle = kHandle,
    .type = SENSOR_TYPE_PROXIMITY,
    .maxRange = kFar,
    .resolution = kFar,
    .power = 1.67f,
    .minDelay = 0,
    .fifoReservedEventCount = 0,
    .fifoMaxEventCount = 0,
    .stringType = SENSOR_STRING_TYPE_PROXIMITY,
    .requiredPermission = "",
    .maxDelay = 0,
    /*
     * The framework only offers a wake-up proximity sensor as the default
     * one. Readings are polled, so a change while the device sleeps is
     * only reported once something else wakes it.
     */
    .flags = SENSOR_FLAG_WAKE_UP | SENSOR_FLAG_ON_CHANGE_MODE,
    .reserved = {},
};

bool readAttr(const std::string& path, char* buf, size_t size) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    ssize_t len = read(fd, buf, size - 1);
    close(fd);
    if (len <= 0) {
        return false;
    }
    buf[len] = '\0';
    return true;
}

// Returns 0 for near, kFar for far, or -1 if the sensor cannot be read.
int readDistance() {
    char buf[16];
    if (!readAttr(gRawPath, buf, sizeof(buf))) {
        return -1;
    }
    int distance = atoi(buf);
    if (distance < 0 || distance > kFar) {
        return -1;
    }
    return distance == 0 ? 0 : kFar;
}

int64_t now() {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

int deviceActivate(struct sensors_poll_device_t*, int handle, int enabled) {
    if (handle != kHandle) {
        return -EINVAL;
    }
    pthread_mutex_lock(&gLock);
    if (enabled && !gEnabled) {
        // Report the current state to whoever turned the sensor on.
        gReportNext = true;
    }
    gEnabled = enabled;
    pthread_cond_broadcast(&gCond);
    pthread_mutex_unlock(&gLock);
    return 0;
}

int deviceBatch(struct sensors_poll_device_1*, int handle, int, int64_t period_ns, int64_t) {
    if (handle != kHandle || period_ns < 0) {
        return -EINVAL;
    }
    pthread_mutex_lock(&gLock);
    gDelayNs = period_ns < kMinDelayNs ? kMinDelayNs : period_ns;
    pthread_mutex_unlock(&gLock);
    return 0;
}

int deviceSetDelay(struct sensors_poll_device_t*, int handle, int64_t ns) {
    return deviceBatch(nullptr, handle, 0, ns, 0);
}

int deviceFlush(struct sensors_poll_device_1*, int handle) {
    if (handle != kHandle) {
        return -EINVAL;
    }
    pthread_mutex_lock(&gLock);
    gPendingFlushes++;
    pthread_cond_broadcast(&gCond);
    pthread_mutex_unlock(&gLock);
    return 0;
}

// Blocks until there is a flush to complete or a changed reading to report.
int devicePoll(struct sensors_poll_device_t*, sensors_event_t* data, int count) {
    static int last = -1;

    if (count < 1) {
        return 0;
    }
    pthread_mutex_lock(&gLock);
    while (true) {
        if (gPendingFlushes > 0) {
            gPendingFlushes--;
            pthread_mutex_unlock(&gLock);
            memset(data, 0, sizeof(*data));
            data->version = META_DATA_VERSION;
            data->type = SENSOR_TYPE_META_DATA;
            data->meta_data.what = META_DATA_FLUSH_COMPLETE;
            data->meta_data.sensor = kHandle;
            return 1;
        }
        if (!gEnabled) {
            pthread_cond_wait(&gCond, &gLock);
            continue;
        }

        bool reportAnyway = gReportNext;
        int64_t delayNs = gDelayNs;
        pthread_mutex_unlock(&gLock);
        int distance = readDistance();
        pthread_mutex_lock(&gLock);

        if (distance >= 0 && gEnabled && (reportAnyway || distance != last)) {
            gReportNext = false;
            pthread_mutex_unlock(&gLock);
            last = distance;
            memset(data, 0, sizeof(*data));
            data->version = sizeof(*data);
            data->sensor = kHandle;
            data->type = SENSOR_TYPE_PROXIMITY;
            data->timestamp = now();
            data->distance = distance;
            return 1;
        }

        // Wait out the period, or until a call changes the state.
        struct timespec deadline;
        clock_gettime(CLOCK_MONOTONIC, &deadline);
        deadline.tv_sec += delayNs / 1000000000;
        deadline.tv_nsec += delayNs % 1000000000;
        if (deadline.tv_nsec >= 1000000000) {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000;
        }
        pthread_cond_timedwait(&gCond, &gLock, &deadline);
    }
}

int deviceClose(struct hw_device_t* device) {
    delete reinterpret_cast<sensors_poll_device_1_t*>(device);
    return 0;
}

int moduleOpen(const struct hw_module_t* module, const char*, struct hw_device_t** device) {
    sensors_poll_device_1_t* dev = new sensors_poll_device_1_t();
    dev->common.tag = HARDWARE_DEVICE_TAG;
    dev->common.version = SENSORS_DEVICE_API_VERSION_1_3;
    dev->common.module = const_cast<hw_module_t*>(module);
    dev->common.close = deviceClose;
    dev->activate = deviceActivate;
    dev->setDelay = deviceSetDelay;
    dev->poll = devicePoll;
    dev->batch = deviceBatch;
    dev->flush = deviceFlush;
    *device = &dev->common;
    return 0;
}

int moduleGetSensorsList(struct sensors_module_t*, struct sensor_t const** list) {
    *list = &kSensor;
    return 1;
}

struct hw_module_methods_t gMethods = {
    .open = moduleOpen,
};

struct sensors_module_t gModule = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = SENSORS_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = SENSORS_HARDWARE_MODULE_ID,
        .name = "IQS253 proximity sensor",
        .author = "The LineageOS Project",
        .methods = &gMethods,
        .dso = nullptr,
        .reserved = {},
    },
    .get_sensors_list = moduleGetSensorsList,
    .set_operation_mode = nullptr,
};

// Finds the IIO device the driver registered.
bool probe() {
    DIR* dir = opendir(kIioDevices);
    if (!dir) {
        return false;
    }
    char buf[32];
    struct dirent* entry;
    while ((entry = readdir(dir))) {
        if (strncmp(entry->d_name, "iio:device", 10)) {
            continue;
        }
        std::string dev = std::string(kIioDevices) + entry->d_name + "/";
        if (readAttr(dev + "name", buf, sizeof(buf)) && !strncmp(buf, kName, strlen(kName))) {
            gRawPath = dev + "in_proximity_raw";
            break;
        }
    }
    closedir(dir);
    if (gRawPath.empty()) {
        return false;
    }

    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&gCond, &attr);
    pthread_condattr_destroy(&attr);

    ALOGI("Proximity sensor at %s", gRawPath.c_str());
    return true;
}

}  // namespace

hw_module_t* proximity_get_module() {
    static bool present = probe();
    return present ? &gModule.common : nullptr;
}
