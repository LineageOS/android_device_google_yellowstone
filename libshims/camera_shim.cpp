/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Shims for the KitKat camera.tegra.so: the framework symbols that it was
 * built against and that Pie dropped or changed the ABI of.
 */

#define LOG_TAG "camera_shim"

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <unistd.h>

#include <new>

#include <log/log.h>
#include <sensor/Sensor.h>
#include <sensor/SensorEventQueue.h>
#include <sensor/SensorManager.h>
#include <system/camera_metadata.h>
#include <utils/Errors.h>
#include <utils/String16.h>
#include <utils/StrongPointer.h>

using namespace android;

/*
 * android::CameraMetadata with the KitKat ABI. Pie's class derives from
 * Parcelable and so has a vtable; the blob embeds 8-byte instances of the old
 * one ({ mBuffer, mLocked }) by value, so it must use this implementation.
 */
namespace android {
class CameraMetadata {
  public:
    CameraMetadata();
    ~CameraMetadata();
    CameraMetadata& operator=(const CameraMetadata& other);
    CameraMetadata& operator=(const camera_metadata_t* buffer);
    const camera_metadata_t* getAndLock();
    status_t unlock(const camera_metadata_t* buffer);
    camera_metadata_t* release();
    void clear();
    void acquire(CameraMetadata& other);
    bool isEmpty() const;
    camera_metadata_ro_entry_t find(uint32_t tag) const;
    status_t update(uint32_t tag, const uint8_t* data, size_t count);
    status_t update(uint32_t tag, const int32_t* data, size_t count);
    status_t update(uint32_t tag, const float* data, size_t count);
    status_t update(uint32_t tag, const int64_t* data, size_t count);
    status_t update(uint32_t tag, const camera_metadata_rational_t* data, size_t count);

  private:
    status_t updateImpl(uint32_t tag, const void* data, size_t count, int type);
    status_t resizeIfNeeded(size_t extraEntries, size_t extraData);

    camera_metadata_t* mBuffer;
    bool mLocked;
};

static_assert(sizeof(CameraMetadata) == 8, "KitKat CameraMetadata is 8 bytes");

CameraMetadata::CameraMetadata() : mBuffer(nullptr), mLocked(false) {}

CameraMetadata::~CameraMetadata() {
    mLocked = false;
    clear();
}

CameraMetadata& CameraMetadata::operator=(const CameraMetadata& other) {
    return operator=(other.mBuffer);
}

CameraMetadata& CameraMetadata::operator=(const camera_metadata_t* buffer) {
    if (mLocked) {
        ALOGE("%s: metadata is locked", __func__);
        return *this;
    }
    if (buffer != mBuffer) {
        camera_metadata_t* copy = buffer ? clone_camera_metadata(buffer) : nullptr;
        clear();
        mBuffer = copy;
    }
    return *this;
}

const camera_metadata_t* CameraMetadata::getAndLock() {
    mLocked = true;
    return mBuffer;
}

status_t CameraMetadata::unlock(const camera_metadata_t* buffer) {
    if (!mLocked) return INVALID_OPERATION;
    if (buffer != mBuffer) return BAD_VALUE;
    mLocked = false;
    return OK;
}

camera_metadata_t* CameraMetadata::release() {
    if (mLocked) {
        ALOGE("%s: metadata is locked", __func__);
        return nullptr;
    }
    camera_metadata_t* released = mBuffer;
    mBuffer = nullptr;
    return released;
}

void CameraMetadata::clear() {
    if (mLocked) {
        ALOGE("%s: metadata is locked", __func__);
        return;
    }
    if (mBuffer) {
        free_camera_metadata(mBuffer);
        mBuffer = nullptr;
    }
}

void CameraMetadata::acquire(CameraMetadata& other) {
    if (mLocked) {
        ALOGE("%s: metadata is locked", __func__);
        return;
    }
    camera_metadata_t* buffer = other.release();
    clear();
    mBuffer = buffer;
}

bool CameraMetadata::isEmpty() const {
    return mBuffer == nullptr || get_camera_metadata_entry_count(mBuffer) == 0;
}

camera_metadata_ro_entry_t CameraMetadata::find(uint32_t tag) const {
    camera_metadata_ro_entry_t entry;
    if (mBuffer == nullptr || find_camera_metadata_ro_entry(mBuffer, tag, &entry) != OK) {
        entry.count = 0;
        entry.data.u8 = nullptr;
    }
    return entry;
}

status_t CameraMetadata::update(uint32_t tag, const uint8_t* data, size_t count) {
    return updateImpl(tag, data, count, TYPE_BYTE);
}

status_t CameraMetadata::update(uint32_t tag, const int32_t* data, size_t count) {
    return updateImpl(tag, data, count, TYPE_INT32);
}

status_t CameraMetadata::update(uint32_t tag, const float* data, size_t count) {
    return updateImpl(tag, data, count, TYPE_FLOAT);
}

status_t CameraMetadata::update(uint32_t tag, const int64_t* data, size_t count) {
    return updateImpl(tag, data, count, TYPE_INT64);
}

status_t CameraMetadata::update(uint32_t tag, const camera_metadata_rational_t* data,
                                size_t count) {
    return updateImpl(tag, data, count, TYPE_RATIONAL);
}

status_t CameraMetadata::resizeIfNeeded(size_t extraEntries, size_t extraData) {
    if (mBuffer == nullptr) {
        mBuffer = allocate_camera_metadata(extraEntries * 2, extraData * 2);
        return mBuffer ? OK : NO_MEMORY;
    }

    size_t entries = get_camera_metadata_entry_count(mBuffer) + extraEntries;
    size_t entryCap = get_camera_metadata_entry_capacity(mBuffer);
    size_t data = get_camera_metadata_data_count(mBuffer) + extraData;
    size_t dataCap = get_camera_metadata_data_capacity(mBuffer);
    if (entries <= entryCap && data <= dataCap) return OK;

    camera_metadata_t* grown = allocate_camera_metadata(
            entries > entryCap ? entries * 2 : entryCap, data > dataCap ? data * 2 : dataCap);
    if (grown == nullptr) return NO_MEMORY;
    if (append_camera_metadata(grown, mBuffer) != OK) {
        free_camera_metadata(grown);
        return UNKNOWN_ERROR;
    }
    free_camera_metadata(mBuffer);
    mBuffer = grown;
    return OK;
}

status_t CameraMetadata::updateImpl(uint32_t tag, const void* data, size_t count, int type) {
    if (mLocked) {
        ALOGE("%s: metadata is locked", __func__);
        return INVALID_OPERATION;
    }
    int tagType = get_camera_metadata_tag_type(tag);
    if (tagType != -1 && tagType != type) {
        ALOGE("%s: tag %#x has type %d, not %d", __func__, tag, tagType, type);
        return INVALID_OPERATION;
    }

    size_t dataSize = calculate_camera_metadata_entry_data_size(type, count);
    status_t res = resizeIfNeeded(1, dataSize);
    if (res != OK) return res;

    camera_metadata_entry_t entry;
    if (find_camera_metadata_entry(mBuffer, tag, &entry) == NAME_NOT_FOUND) {
        if (count == 0) return OK;
        res = add_camera_metadata_entry(mBuffer, tag, data, count);
    } else if (count == 0) {
        res = delete_camera_metadata_entry(mBuffer, entry.index);
    } else {
        res = update_camera_metadata_entry(mBuffer, entry.index, data, count, nullptr);
    }
    if (res != OK) ALOGE("%s: updating tag %#x failed: %d", __func__, tag, res);
    return res;
}
}  // namespace android

extern "C" {

/*
 * android::Fence. Pie's libui still exports Fence(int) with the same layout
 * ({ LightRefBase count, fd }), but the destructor is no longer exported and
 * wait() takes an int.
 */
status_t _ZN7android5Fence4waitEi(void* fence, int timeout);

status_t _ZN7android5Fence4waitEj(void* fence, unsigned int timeout) {
    return _ZN7android5Fence4waitEi(fence, (int)timeout);
}

void _ZN7android5FenceD1Ev(void* fence) {
    int* fd = (int*)((char*)fence + sizeof(int32_t));
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
}

/*
 * The blob got this run-time helper (double to int64, truncating) from
 * libcameraservice, which it no longer links, and libc does not export it.
 * The build links libgcc's copy hidden, and pulling that in would clash with
 * this one, so convert with the VFP's 32-bit conversions instead.
 */
long long __aeabi_d2lz(double a) {
    if (a != a) return 0;
    const bool neg = a < 0;
    const double x = neg ? -a : a;
    if (x >= 9223372036854775808.0) return neg ? INT64_MIN : INT64_MAX;
    // Both steps are exact: scaling by 2^32, and the remainder is < 2^32.
    const uint32_t hi = static_cast<uint32_t>(x / 4294967296.0);
    const uint32_t lo = static_cast<uint32_t>(x - static_cast<double>(hi) * 4294967296.0);
    const uint64_t v = (static_cast<uint64_t>(hi) << 32) | lo;
    return neg ? static_cast<long long>(0 - v) : static_cast<long long>(v);
}

/* libcutils dropped the out-of-line atomics. */
int32_t android_atomic_inc(volatile int32_t* addr) {
    return __atomic_fetch_add(addr, 1, __ATOMIC_SEQ_CST);
}

int32_t android_atomic_dec(volatile int32_t* addr) {
    return __atomic_fetch_sub(addr, 1, __ATOMIC_SEQ_CST);
}

int32_t android_atomic_acquire_load(volatile const int32_t* addr) {
    return __atomic_load_n(addr, __ATOMIC_ACQUIRE);
}

/*
 * android::SensorManager. The blob creates it through an inlined
 * Singleton<SensorManager>::getInstance(): it locks sLock, then if sInstance
 * is NULL it allocates 36 bytes and runs the old default constructor. Pie's
 * SensorManager is bigger and per-package, so the object the blob allocates
 * only holds a pointer to the real instance, and every SensorManager method
 * it calls is forwarded through that pointer.
 */
pthread_mutex_t _ZN7android9SingletonINS_13SensorManagerEE5sLockE = PTHREAD_MUTEX_INITIALIZER;
void* _ZN7android9SingletonINS_13SensorManagerEE9sInstanceE = nullptr;

static SensorManager* realManager(void* self) {
    return *(SensorManager**)self;
}

void _ZN7android13SensorManagerC1Ev(void* self) {
    *(SensorManager**)self =
            &SensorManager::getInstanceForPackage(String16("android.hardware.camera"));
}

void _ZN7android13SensorManager16createEventQueueEv(sp<SensorEventQueue>* ret, void* self) {
    new (ret) sp<SensorEventQueue>(realManager(self)->createEventQueue());
}

/*
 * Pie exports getDefaultSensor(int) under the same name, so the blob would
 * call it on the fake object; interpose it and call the real one from
 * libsensor.
 */
const Sensor* _ZN7android13SensorManager16getDefaultSensorEi(void* self, int type) {
    typedef const Sensor* (*GetDefaultSensor)(SensorManager*, int);
    static GetDefaultSensor real;
    if (real == nullptr) {
        void* lib = dlopen("libsensor.so", RTLD_NOW);
        if (lib) real = (GetDefaultSensor)dlsym(lib, "_ZN7android13SensorManager16getDefaultSensorEi");
        if (real == nullptr) {
            ALOGE("%s: cannot find SensorManager::getDefaultSensor: %s", __func__, dlerror());
            return nullptr;
        }
    }
    return real(realManager(self), type);
}

}  // extern "C"
