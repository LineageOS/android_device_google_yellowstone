/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Camera HAL for yellowstone: runs the stock KitKat camera HAL.
 *
 * The stock camera.tegra.so (camera module 2.1, camera device 3.0) and the
 * NVIDIA libraries under it are loaded into a linker namespace of their own,
 * from CAMERA_KK_LIB_PATH, because they need the KitKat versions of the
 * NVIDIA base libraries that the rest of the system has newer copies of.
 * Only the Android system libraries are shared with the default namespace;
 * libcamera_metadata is not, as the stock HAL numbers metadata tags the
 * KitKat way (see KkMetadata).
 *
 * Pie's camera provider needs device version 3.2 or later, so this module
 * reports 3.2 and adapts the device:
 *  - the static metadata gets the keys that 3.2 made mandatory, derived from
 *    the deprecated keys the HAL still reports;
 *  - capture results are translated to the 3.2 struct (partial results);
 *  - register_stream_buffers goes away; the stock HAL already ignores it.
 *
 * The rear camera's white flash hangs off the sensor hub, which the stock
 * HAL never drove. The wrapper switches it as a torch: for set_torch_mode
 * (module 2.4), for FLASH_MODE_TORCH, and in place of a flash, from the
 * precapture trigger to the still capture's result. ON_ALWAYS_FLASH always
 * fires; ON_AUTO_FLASH fires in low light, judged from the exposure the
 * stock AE settles on without the torch, and reports FLASH_REQUIRED then.
 *
 * The stock HAL lists the rear, fisheye and front cameras, in that order,
 * whatever nvcamera.conf says. Apps that toggle between camera 0 and 1
 * expect the front camera second, so the framework sees rear, front, fisheye.
 *
 * The stock HAL leaves out the AF state of its fixed focus cameras, which
 * 3.2 requires in results; the wrapper reports them INACTIVE.
 */

#define LOG_TAG "CameraWrapper"

#include <android/dlext.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <array>
#include <mutex>
#include <vector>

#include <hardware/camera3.h>
#include <hardware/camera_common.h>
#include <log/log.h>
#include <sync/sync.h>
#include <system/camera_metadata.h>

#include "KkMetadata.h"
#include "StaticMetadata.h"

#define CAMERA_KK_LIB_PATH "/vendor/lib/camera-kk"
#define CAMERA_KK_HAL "camera.tegra.so"

/* The Android system libraries the stock camera stack takes from the system. */
static const char* const kSharedLibs =
        "libc.so:libm.so:libdl.so:liblog.so:libcutils.so:libutils.so:libbinder.so:"
        "libui.so:libgui.so:libhardware.so:libhardware_legacy.so:libsensor.so:libsync.so:"
        "libEGL.so:libGLESv2.so:libandroid.so:libjnigraphics.so:libpng.so:libz.so:"
        "libstdc++.so:libc++.so:libw.so:"
        /* The asBinder() members libpowerservice_client.so still calls. */
        "libshim_binder.so:"
        /* The power hinting client, which is stubbed out in /vendor/lib. */
        "libphs.so";

enum {
    ANDROID_NAMESPACE_TYPE_REGULAR = 0,
};

/*
 * The namespace API lives in libdl_android, which vendor modules cannot link
 * against, so look it up at run time.
 */
typedef struct android_namespace_t* (*CreateNamespaceFn)(
        const char* name, const char* ld_library_path, const char* default_library_path,
        uint64_t type, const char* permitted_when_isolated_path,
        struct android_namespace_t* parent);
typedef bool (*LinkNamespacesFn)(struct android_namespace_t* from,
                                 struct android_namespace_t* to,
                                 const char* shared_libs_sonames);

/* The KitKat (device 3.0) camera3_capture_result: no input buffer, no partials. */
struct kk_camera3_capture_result {
    uint32_t frame_number;
    const camera_metadata_t* result;
    uint32_t num_output_buffers;
    const camera3_stream_buffer_t* output_buffers;
};

namespace {

/* The stock HAL's camera for each framework camera id. */
constexpr int kKkCameraIds[] = {0, 2, 1};

int toKkId(int id) {
    return id >= 0 && id < (int)(sizeof(kKkCameraIds) / sizeof(kKkCameraIds[0])) ? kKkCameraIds[id]
                                                                                   : id;
}

/* The camera next to the white flash, and its sensor hub torch commands. */
constexpr int kFlashCamera = 0;
constexpr char kFlashCameraId[] = "0";
constexpr char kSensorHubMisc[] = "/dev/sh_misc";
constexpr uint8_t kHubMagic = 'T';
constexpr uint8_t kHubTorchOn = 0x37;
constexpr uint8_t kHubTorchOff = 0x38;
constexpr uint8_t kHubWhiteFlash = 0x06;

/* Low light, for ON_AUTO_FLASH: the stock AE runs out of exposure time. */
constexpr int64_t kLowLightExposureNs = 30000000;
constexpr int32_t kLowLightSensitivity = 800;

/* How long to wait for a buffer's acquire fence before giving it to the stock HAL. */
constexpr int kAcquireFenceTimeoutMs = 1000;

std::mutex gLoadLock;
camera_module_t* gKkModule;
yellowstone::KkMetadata gMetadata;
std::vector<camera_metadata_t*> gStaticInfo;
const camera_module_callbacks_t* gCallbacks;

// Torch state, under gTorchLock.
std::mutex gTorchLock;
bool gTorchOn;
bool gFlashCameraOpen;

/* Sends one torch command; the sensor hub driver appends the CRC. */
int switchTorch(bool on) {
    int fd = open(kSensorHubMisc, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        ALOGE("%s: cannot open %s: %s", __func__, kSensorHubMisc, strerror(errno));
        return -errno;
    }
    uint8_t msg[] = {kHubMagic, on ? kHubTorchOn : kHubTorchOff, kHubWhiteFlash, 0, 0};
    ssize_t written = write(fd, msg, sizeof(msg));
    int err = errno;
    close(fd);
    if (written != sizeof(msg)) {
        ALOGE("%s: cannot send torch %s: %s", __func__, on ? "on" : "off", strerror(err));
        return -EIO;
    }
    return 0;
}

void notifyTorchStatus(int status) {
    if (gCallbacks && gCallbacks->torch_mode_status_change) {
        gCallbacks->torch_mode_status_change(gCallbacks, kFlashCameraId, status);
    }
}

int loadKkModule() {
    std::lock_guard<std::mutex> lock(gLoadLock);
    if (gKkModule) return 0;

    void* libdl = dlopen("libdl_android.so", RTLD_NOW);
    auto createNamespace = libdl ? (CreateNamespaceFn)dlsym(libdl, "android_create_namespace")
                                 : nullptr;
    auto linkNamespaces = libdl ? (LinkNamespacesFn)dlsym(libdl, "android_link_namespaces")
                                : nullptr;
    if (!createNamespace || !linkNamespaces) {
        ALOGE("%s: cannot find the linker namespace API: %s", __func__, dlerror());
        return -EINVAL;
    }

    android_namespace_t* ns = createNamespace(
            "camera-kk", CAMERA_KK_LIB_PATH, CAMERA_KK_LIB_PATH,
            ANDROID_NAMESPACE_TYPE_REGULAR, nullptr, nullptr);
    if (!ns) {
        ALOGE("%s: cannot create linker namespace: %s", __func__, dlerror());
        return -EINVAL;
    }
    if (!linkNamespaces(ns, nullptr, kSharedLibs)) {
        ALOGE("%s: cannot link linker namespace: %s", __func__, dlerror());
        return -EINVAL;
    }

    android_dlextinfo info = {};
    info.flags = ANDROID_DLEXT_USE_NAMESPACE;
    info.library_namespace = ns;
    void* handle = android_dlopen_ext(CAMERA_KK_HAL, RTLD_NOW, &info);
    if (!handle) {
        ALOGE("%s: cannot load %s: %s", __func__, CAMERA_KK_HAL, dlerror());
        return -EINVAL;
    }

    camera_module_t* module = (camera_module_t*)dlsym(handle, HAL_MODULE_INFO_SYM_AS_STR);
    if (!module) {
        ALOGE("%s: %s has no module info", __func__, CAMERA_KK_HAL);
        dlclose(handle);
        return -EINVAL;
    }

    /*
     * The stock HAL reads gralloc buffers through a shim that needs the
     * current libnvgr, which only the default namespace has.
     */
    void* nvgr = dlopen("libnvgr.so", RTLD_NOW);
    void* nvgrShim = android_dlopen_ext("libshim_nvgr.so", RTLD_NOW, &info);
    auto setHooks = nvgrShim ? (void (*)(void*, void*))dlsym(nvgrShim, "yellowstone_nvgr_set_hooks")
                             : nullptr;
    void* getSurfaces = nvgr ? dlsym(nvgr, "nvgr_get_surfaces") : nullptr;
    void* incWriteCount = nvgr ? dlsym(nvgr, "nvgr_inc_write_count") : nullptr;
    if (!setHooks || !getSurfaces || !incWriteCount) {
        ALOGE("%s: cannot connect the stock HAL to libnvgr", __func__);
        dlclose(handle);
        return -EINVAL;
    }
    setHooks(getSurfaces, incWriteCount);

    // Already loaded in the namespace as a dependency of the HAL.
    void* metadataLib = android_dlopen_ext("libcamera_metadata.so", RTLD_NOW, &info);
    if (!metadataLib || !gMetadata.init(metadataLib)) {
        ALOGE("%s: cannot use the stock libcamera_metadata: %s", __func__, dlerror());
        dlclose(handle);
        return -EINVAL;
    }

    int count = module->get_number_of_cameras();
    gStaticInfo.assign(count < 0 ? 0 : count, nullptr);
    gKkModule = module;
    ALOGI("loaded %s (%s), %d cameras", CAMERA_KK_HAL, module->common.name, count);
    return 0;
}

/* Device */

/* Far more frames than are ever in flight: the stock HAL holds at most 7 buffers a stream. */
constexpr uint32_t kFramesInFlight = 64;

struct WrappedDevice {
    camera3_device_t device;  // must be first: the framework's handle
    camera3_device_t* kk;
    const camera3_callback_ops_t* frameworkOps;
    camera3_callback_ops_t kkOps;
    // The converted static metadata, which lives as long as the module.
    const camera_metadata_t* staticInfo;
    // ANDROID_REQUEST_PARTIAL_RESULT_COUNT of the static metadata
    uint32_t partialResultCount;
    // Flash camera only: the torch, which also stands in for the flash.
    bool hasFlash;
    std::mutex torchLock;
    bool torchOn;            // as last sent to the sensor hub
    uint8_t aeMode;          // from the last settings
    uint8_t flashMode;       // from the last settings
    bool preflash;           // a flash precapture is running
    int64_t flashFrame;      // the still capture the flash fires for, or -1
    bool lowLight;           // as last metered with the torch off
    // Converted request templates, which must live as long as the device.
    std::mutex templateLock;
    std::array<camera_metadata_t*, CAMERA3_TEMPLATE_COUNT> templates{};
    /*
     * The camera service numbers a request before it gets its buffers, and
     * drops it if it cannot, so its frame numbers can skip. The stock HAL
     * then waits for the skipped frames forever, so it gets consecutive
     * numbers of its own, and results map back through these.
     */
    std::mutex frameLock;
    uint32_t nextKkFrame = 0;
    std::array<uint32_t, kFramesInFlight> frameworkFrames{};
};

/* Returns the framework's frame number for one of the stock HAL's. */
uint32_t toFrameworkFrame(WrappedDevice* w, uint32_t kkFrame) {
    std::lock_guard<std::mutex> lock(w->frameLock);
    return w->frameworkFrames[kkFrame % kFramesInFlight];
}

WrappedDevice* fromDevice(const camera3_device_t* device) {
    return (WrappedDevice*)device;
}

/* Lights the torch as the device's state asks; call with torchLock held. */
void updateTorch(WrappedDevice* w) {
    bool on = w->flashMode == ANDROID_FLASH_MODE_TORCH || w->preflash || w->flashFrame >= 0;
    if (on != w->torchOn && !switchTorch(on)) w->torchOn = on;
}

/*
 * Adds the AF state the stock HAL leaves out to the results that report
 * 3A state, meters for auto flash, and reports FLASH_REQUIRED when it would
 * fire. *metadata may be replaced.
 */
void fixUp3aState(WrappedDevice* w, camera_metadata_t** metadata) {
    camera_metadata_entry_t ae;
    if (find_camera_metadata_entry(*metadata, ANDROID_CONTROL_AE_STATE, &ae)) return;

    if (w->hasFlash) {
        std::lock_guard<std::mutex> lock(w->torchLock);
        camera_metadata_ro_entry_t exposure, sensitivity;
        if (!w->torchOn &&
            !find_camera_metadata_ro_entry(*metadata, ANDROID_SENSOR_EXPOSURE_TIME, &exposure) &&
            !find_camera_metadata_ro_entry(*metadata, ANDROID_SENSOR_SENSITIVITY, &sensitivity)) {
            w->lowLight = exposure.data.i64[0] >= kLowLightExposureNs &&
                          sensitivity.data.i32[0] >= kLowLightSensitivity;
        }
        if (w->aeMode == ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH &&
            (w->lowLight || w->preflash) &&
            ae.data.u8[0] == ANDROID_CONTROL_AE_STATE_CONVERGED) {
            uint8_t required = ANDROID_CONTROL_AE_STATE_FLASH_REQUIRED;
            update_camera_metadata_entry(*metadata, ae.index, &required, 1, nullptr);
        }
    }

    camera_metadata_ro_entry_t af;
    if (!find_camera_metadata_ro_entry(*metadata, ANDROID_CONTROL_AF_STATE, &af)) return;
    camera_metadata_t* grown = allocate_camera_metadata(
            get_camera_metadata_entry_count(*metadata) + 1,
            get_camera_metadata_data_count(*metadata));
    if (!grown) return;
    uint8_t inactive = ANDROID_CONTROL_AF_STATE_INACTIVE;
    if (append_camera_metadata(grown, *metadata) ||
        add_camera_metadata_entry(grown, ANDROID_CONTROL_AF_STATE, &inactive, 1)) {
        free_camera_metadata(grown);
        return;
    }
    free_camera_metadata(*metadata);
    *metadata = grown;
}

/*
 * Follows the flash controls of a request and returns the settings to pass
 * on, with the flash AE modes, which the stock HAL does not know, made ON.
 * Returns nullptr to pass the request's own settings.
 */
camera_metadata_t* trackFlash(WrappedDevice* w, const camera3_capture_request_t* request) {
    const camera_metadata_t* settings = request->settings;
    if (!w->hasFlash || !settings) return nullptr;  // none: the previous ones apply

    std::lock_guard<std::mutex> lock(w->torchLock);
    camera_metadata_ro_entry_t e;
    if (!find_camera_metadata_ro_entry(settings, ANDROID_CONTROL_AE_MODE, &e)) {
        w->aeMode = e.data.u8[0];
    }
    if (!find_camera_metadata_ro_entry(settings, ANDROID_FLASH_MODE, &e)) {
        w->flashMode = e.data.u8[0];
    }
    bool flashAe = w->aeMode == ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH ||
                   w->aeMode == ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH;
    // Decided once, before the torch's own light changes the metering.
    bool fire = w->aeMode == ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH || w->lowLight;
    if (!flashAe) {
        w->preflash = false;
    } else if (!find_camera_metadata_ro_entry(settings, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
                                              &e)) {
        if (e.data.u8[0] == ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_START) w->preflash = fire;
        if (e.data.u8[0] == ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_CANCEL) w->preflash = false;
    }
    if (flashAe && (fire || w->preflash) &&
        !find_camera_metadata_ro_entry(settings, ANDROID_CONTROL_CAPTURE_INTENT, &e) &&
        e.data.u8[0] == ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE) {
        w->flashFrame = request->frame_number;
    }
    updateTorch(w);

    if (!flashAe) return nullptr;
    camera_metadata_t* adjusted = clone_camera_metadata(settings);
    camera_metadata_entry_t ae;
    if (adjusted && !find_camera_metadata_entry(adjusted, ANDROID_CONTROL_AE_MODE, &ae)) {
        uint8_t on = ANDROID_CONTROL_AE_MODE_ON;
        update_camera_metadata_entry(adjusted, ae.index, &on, 1, nullptr);
    }
    return adjusted;
}

WrappedDevice* fromKkOps(const camera3_callback_ops_t* ops) {
    return (WrappedDevice*)((char*)ops - offsetof(WrappedDevice, kkOps));
}

void kkProcessCaptureResult(const camera3_callback_ops_t* ops,
                            const camera3_capture_result_t* kkResult) {
    WrappedDevice* w = fromKkOps(ops);
    const kk_camera3_capture_result* r = (const kk_camera3_capture_result*)kkResult;

    camera_metadata_t* metadata = gMetadata.toPie(r->result);
    if (r->result && !metadata) {
        ALOGE("%s: cannot convert the metadata of frame %u", __func__,
              toFrameworkFrame(w, r->frame_number));
    }

    if (metadata) fixUp3aState(w, &metadata);

    uint32_t frame = toFrameworkFrame(w, r->frame_number);
    camera3_capture_result_t result = {};
    result.frame_number = frame;
    result.result = metadata;
    result.num_output_buffers = r->num_output_buffers;
    result.output_buffers = r->output_buffers;
    result.input_buffer = nullptr;
    result.partial_result = 0;
    if (metadata) {
        /*
         * With the usePartialResult quirk, the stock HAL marks early metadata
         * as partial; the rest of it comes with the final result.
         */
        camera_metadata_entry_t quirk;
        bool partial = false;
        if (!find_camera_metadata_entry(metadata, ANDROID_QUIRKS_PARTIAL_RESULT, &quirk)) {
            partial = quirk.data.u8[0] == ANDROID_QUIRKS_PARTIAL_RESULT_PARTIAL;
            delete_camera_metadata_entry(metadata, quirk.index);
        }
        result.partial_result = partial ? 1 : w->partialResultCount;
    }

    w->frameworkOps->process_capture_result(w->frameworkOps, &result);
    if (metadata) free_camera_metadata(metadata);

    // The flash's still capture is done once its image is.
    if (w->hasFlash && r->num_output_buffers) {
        std::lock_guard<std::mutex> lock(w->torchLock);
        if (w->flashFrame == frame) {
            w->flashFrame = -1;
            w->preflash = false;
            updateTorch(w);
        }
    }
}

void kkNotify(const camera3_callback_ops_t* ops, const camera3_notify_msg_t* msg) {
    // camera3_notify_msg has the same layout in 3.0 and 3.2.
    WrappedDevice* w = fromKkOps(ops);
    camera3_notify_msg_t m = *msg;
    if (m.type == CAMERA3_MSG_SHUTTER) {
        m.message.shutter.frame_number = toFrameworkFrame(w, m.message.shutter.frame_number);
    } else if (m.type == CAMERA3_MSG_ERROR && m.message.error.error_code != CAMERA3_MSG_ERROR_DEVICE) {
        m.message.error.frame_number = toFrameworkFrame(w, m.message.error.frame_number);
    }
    w->frameworkOps->notify(w->frameworkOps, &m);
}

int deviceInitialize(const camera3_device_t* device, const camera3_callback_ops_t* ops) {
    WrappedDevice* w = fromDevice(device);
    w->frameworkOps = ops;
    return w->kk->ops->initialize(w->kk, &w->kkOps);
}

/*
 * camera3_stream_configuration, camera3_stream and camera3_capture_request only
 * grew fields at their ends since 3.0, so they are passed through unchanged.
 */
bool isAdvertised(const camera_metadata_t* info, const camera3_stream_t* stream) {
    camera_metadata_ro_entry_t entry;
    if (!info || stream->stream_type != CAMERA3_STREAM_OUTPUT ||
        find_camera_metadata_ro_entry(info, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                                      &entry)) {
        return false;
    }
    for (size_t i = 0; i + 3 < entry.count; i += 4) {
        if (entry.data.i32[i] == stream->format && entry.data.i32[i + 1] == (int32_t)stream->width &&
            entry.data.i32[i + 2] == (int32_t)stream->height &&
            entry.data.i32[i + 3] == ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT) {
            return true;
        }
    }
    return false;
}

int deviceConfigureStreams(const camera3_device_t* device,
                           camera3_stream_configuration_t* config) {
    WrappedDevice* w = fromDevice(device);
    if (config->operation_mode != CAMERA3_STREAM_CONFIGURATION_NORMAL_MODE) {
        ALOGE("%s: unsupported operation mode %#x", __func__, config->operation_mode);
        return -EINVAL;
    }
    /*
     * The stock HAL accepts sizes it never advertised and then stalls on
     * them (JPEG at 1920x1080 on the front camera, for one).
     */
    for (uint32_t i = 0; i < config->num_streams; i++) {
        const camera3_stream_t* stream = config->streams[i];
        if (!isAdvertised(w->staticInfo, stream)) {
            ALOGE("%s: unsupported stream: type %d format %#x %ux%u", __func__,
                  stream->stream_type, stream->format, stream->width, stream->height);
            return -EINVAL;
        }
    }
    return w->kk->ops->configure_streams(w->kk, config);
}

const camera_metadata_t* deviceConstructDefaultRequestSettings(const camera3_device_t* device,
                                                               int type) {
    WrappedDevice* w = fromDevice(device);
    if (type < 1 || type >= CAMERA3_TEMPLATE_COUNT) return nullptr;

    std::lock_guard<std::mutex> lock(w->templateLock);
    if (!w->templates[type]) {
        const camera_metadata_t* kk = w->kk->ops->construct_default_request_settings(w->kk, type);
        if (!kk) return nullptr;
        w->templates[type] = gMetadata.toPie(kk);
    }
    return w->templates[type];
}

void consumeAcquireFence(camera3_stream_buffer_t* buffer) {
    if (buffer->acquire_fence < 0) return;
    if (sync_wait(buffer->acquire_fence, kAcquireFenceTimeoutMs)) {
        ALOGW("%s: waiting on acquire fence %d failed: %s", __func__, buffer->acquire_fence,
              strerror(errno));
    }
    close(buffer->acquire_fence);
    buffer->acquire_fence = -1;
}

int deviceProcessCaptureRequest(const camera3_device_t* device,
                                camera3_capture_request_t* request) {
    WrappedDevice* w = fromDevice(device);

    camera_metadata_t* adjusted = trackFlash(w, request);
    const camera_metadata_t* pieSettings = adjusted ? adjusted : request->settings;

    // Settings are only valid during the call, so the stock HAL copies them.
    camera3_capture_request_t kkRequest = *request;
    camera_metadata_t* settings = gMetadata.toKk(pieSettings);
    if (adjusted) free_camera_metadata(adjusted);
    if (request->settings && !settings) return -ENOMEM;
    kkRequest.settings = settings;

    /*
     * The HAL owns the acquire fences, but the stock HAL closes them more
     * than once, which trips fdsan. Wait on and close them here, and hand
     * the stock HAL buffers that are ready.
     */
    std::vector<camera3_stream_buffer_t> outputs(
            request->output_buffers, request->output_buffers + request->num_output_buffers);
    for (camera3_stream_buffer_t& b : outputs) consumeAcquireFence(&b);
    kkRequest.output_buffers = outputs.data();
    camera3_stream_buffer_t input;
    if (request->input_buffer) {
        input = *request->input_buffer;
        consumeAcquireFence(&input);
        kkRequest.input_buffer = &input;
    }

    // The framework sends one request at a time, so only results race with this.
    uint32_t kkFrame;
    {
        std::lock_guard<std::mutex> lock(w->frameLock);
        kkFrame = w->nextKkFrame;
        w->frameworkFrames[kkFrame % kFramesInFlight] = request->frame_number;
    }
    kkRequest.frame_number = kkFrame;

    int ret = w->kk->ops->process_capture_request(w->kk, &kkRequest);
    gMetadata.freeKk(settings);
    // A request the stock HAL turns down does not use up its number.
    if (!ret) {
        std::lock_guard<std::mutex> lock(w->frameLock);
        w->nextKkFrame++;
    }
    return ret;
}

void deviceDump(const camera3_device_t* device, int fd) {
    WrappedDevice* w = fromDevice(device);
    if (w->kk->ops->dump) w->kk->ops->dump(w->kk, fd);
}

/*
 * flush() only became part of the HAL contract with device version 3.1,
 * and the stock 3.0 HAL's own flush never returns. Let in-flight requests
 * complete normally instead; the camera service waits for them to drain.
 */
int deviceFlush(const camera3_device_t*) {
    return 0;
}

camera3_device_ops_t gDeviceOps = {
        .initialize = deviceInitialize,
        .configure_streams = deviceConfigureStreams,
        .register_stream_buffers = nullptr,
        .construct_default_request_settings = deviceConstructDefaultRequestSettings,
        .process_capture_request = deviceProcessCaptureRequest,
        .get_metadata_vendor_tag_ops = nullptr,
        .dump = deviceDump,
        .flush = deviceFlush,
        .reserved = {},
};

int deviceClose(hw_device_t* device) {
    WrappedDevice* w = fromDevice((camera3_device_t*)device);
    int ret = w->kk->common.close(&w->kk->common);
    if (w->hasFlash) {
        std::lock_guard<std::mutex> lock(gTorchLock);
        std::lock_guard<std::mutex> torchLock(w->torchLock);
        if (w->torchOn) switchTorch(false);
        gFlashCameraOpen = false;
        notifyTorchStatus(TORCH_MODE_STATUS_AVAILABLE_OFF);
    }
    for (camera_metadata_t* t : w->templates) {
        if (t) free_camera_metadata(t);
    }
    delete w;
    return ret;
}

/* Module */

int moduleGetCameraInfo(int id, struct camera_info* info);

int moduleOpen(const hw_module_t* module, const char* id, hw_device_t** device) {
    int ret = loadKkModule();
    if (ret) return ret;

    // Builds the static metadata that stream configurations are checked against.
    struct camera_info info;
    ret = moduleGetCameraInfo(strtol(id, nullptr, 10), &info);
    if (ret) return ret;

    char kkId[12];
    snprintf(kkId, sizeof(kkId), "%d", toKkId(strtol(id, nullptr, 10)));
    hw_device_t* kkDevice = nullptr;
    ret = gKkModule->common.methods->open(&gKkModule->common, kkId, &kkDevice);
    if (ret) {
        ALOGE("%s: opening camera %s failed: %d", __func__, id, ret);
        return ret;
    }
    if (kkDevice->version != CAMERA_DEVICE_API_VERSION_3_0) {
        ALOGE("%s: camera %s has unexpected device version %#x", __func__, id,
              kkDevice->version);
        kkDevice->close(kkDevice);
        return -EINVAL;
    }

    WrappedDevice* w = new WrappedDevice();
    w->kk = (camera3_device_t*)kkDevice;
    w->partialResultCount = 1;
    w->hasFlash = strtol(id, nullptr, 10) == kFlashCamera;
    w->torchOn = false;
    w->aeMode = ANDROID_CONTROL_AE_MODE_ON;
    w->flashMode = ANDROID_FLASH_MODE_OFF;
    w->preflash = false;
    w->flashFrame = -1;
    w->lowLight = false;
    if (w->hasFlash) {
        // The device owns the flash while it is open.
        std::lock_guard<std::mutex> lock(gTorchLock);
        if (gTorchOn) switchTorch(false);
        gTorchOn = false;
        gFlashCameraOpen = true;
        notifyTorchStatus(TORCH_MODE_STATUS_NOT_AVAILABLE);
    }
    {
        std::lock_guard<std::mutex> lock(gLoadLock);
        size_t index = strtoul(id, nullptr, 10);
        camera_metadata_ro_entry_t entry;
        w->staticInfo = index < gStaticInfo.size() ? gStaticInfo[index] : nullptr;
        if (w->staticInfo && !find_camera_metadata_ro_entry(
                                     w->staticInfo, ANDROID_REQUEST_PARTIAL_RESULT_COUNT, &entry)) {
            w->partialResultCount = entry.data.i32[0];
        }
    }
    w->kkOps.process_capture_result = kkProcessCaptureResult;
    w->kkOps.notify = kkNotify;
    w->device.common.tag = HARDWARE_DEVICE_TAG;
    w->device.common.version = CAMERA_DEVICE_API_VERSION_3_2;
    w->device.common.module = const_cast<hw_module_t*>(module);
    w->device.common.close = deviceClose;
    w->device.ops = &gDeviceOps;
    w->device.priv = nullptr;

    *device = &w->device.common;
    return 0;
}

int moduleGetNumberOfCameras() {
    if (loadKkModule()) return 0;
    return gKkModule->get_number_of_cameras();
}

int moduleGetCameraInfo(int id, struct camera_info* info) {
    if (loadKkModule()) return -ENODEV;
    if (id < 0 || (size_t)id >= gStaticInfo.size()) return -EINVAL;

    // The stock HAL only fills in the 3.0-era fields.
    struct camera_info kkInfo = {};
    int ret = gKkModule->get_camera_info(toKkId(id), &kkInfo);
    if (ret) return ret;

    {
        std::lock_guard<std::mutex> lock(gLoadLock);
        if (!gStaticInfo[id]) {
            camera_metadata_t* converted = gMetadata.toPie(kkInfo.static_camera_characteristics);
            if (!converted) return -ENOMEM;
            gStaticInfo[id] = yellowstone::buildStaticMetadata(converted, kkInfo.facing,
                                                             id == kFlashCamera);
            free_camera_metadata(converted);
            if (!gStaticInfo[id]) return -ENOMEM;
        }
    }

    *info = {};
    info->facing = kkInfo.facing;
    info->orientation = kkInfo.orientation;
    info->device_version = CAMERA_DEVICE_API_VERSION_3_2;
    info->static_camera_characteristics = gStaticInfo[id];
    info->resource_cost = 100;
    info->conflicting_devices = nullptr;
    info->conflicting_devices_length = 0;
    return 0;
}

int moduleSetCallbacks(const camera_module_callbacks_t* callbacks) {
    if (loadKkModule()) return -ENODEV;
    // camera_module_callbacks grew torch_mode_status_change at its end, which
    // the stock HAL does not know about.
    gCallbacks = callbacks;
    return gKkModule->set_callbacks(callbacks);
}

int moduleSetTorchMode(const char* id, bool enabled) {
    if (strtol(id, nullptr, 10) != kFlashCamera) return -ENOSYS;

    std::lock_guard<std::mutex> lock(gTorchLock);
    if (gFlashCameraOpen) return -EBUSY;
    int ret = switchTorch(enabled);
    if (ret) return ret;
    gTorchOn = enabled;
    notifyTorchStatus(enabled ? TORCH_MODE_STATUS_AVAILABLE_ON : TORCH_MODE_STATUS_AVAILABLE_OFF);
    return 0;
}

hw_module_methods_t gModuleMethods = {
        .open = moduleOpen,
};

}  // namespace

extern "C" {
camera_module_t HAL_MODULE_INFO_SYM __attribute__((visibility("default"))) = {
        .common =
                {
                        .tag = HARDWARE_MODULE_TAG,
                        .module_api_version = CAMERA_MODULE_API_VERSION_2_4,
                        .hal_api_version = HARDWARE_HAL_API_VERSION,
                        .id = CAMERA_HARDWARE_MODULE_ID,
                        .name = "yellowstone camera HAL (stock HAL3.0 adapter)",
                        .author = "The LineageOS Project",
                        .methods = &gModuleMethods,
                        .dso = nullptr,
                        .reserved = {},
                },
        .get_number_of_cameras = moduleGetNumberOfCameras,
        .get_camera_info = moduleGetCameraInfo,
        .set_callbacks = moduleSetCallbacks,
        .get_vendor_tag_ops = nullptr,
        .open_legacy = nullptr,
        .set_torch_mode = moduleSetTorchMode,
        .init = nullptr,
        .reserved = {},
};
}
