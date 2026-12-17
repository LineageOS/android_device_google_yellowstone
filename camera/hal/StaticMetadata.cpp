/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "CameraWrapper"

#include "StaticMetadata.h"

#include <map>
#include <vector>

#include <hardware/camera_common.h>
#include <log/log.h>

namespace yellowstone {

namespace {

/* A mutable copy of a metadata buffer, rebuilt into a new one at the end. */
class Builder {
  public:
    explicit Builder(const camera_metadata_t* src) {
        size_t count = get_camera_metadata_entry_count(src);
        for (size_t i = 0; i < count; i++) {
            camera_metadata_ro_entry_t e;
            if (get_camera_metadata_ro_entry(src, i, &e)) continue;
            size_t size = camera_metadata_type_size[e.type] * e.count;
            Entry& out = mEntries[e.tag];
            out.type = e.type;
            out.count = e.count;
            out.data.assign(e.data.u8, e.data.u8 + size);
        }
    }

    bool has(uint32_t tag) const { return mEntries.count(tag) != 0; }

    template <typename T>
    std::vector<T> get(uint32_t tag) const {
        auto it = mEntries.find(tag);
        if (it == mEntries.end()) return {};
        const T* data = reinterpret_cast<const T*>(it->second.data.data());
        return std::vector<T>(data, data + it->second.count);
    }

    template <typename T>
    void set(uint32_t tag, const std::vector<T>& values) {
        Entry& e = mEntries[tag];
        e.type = get_camera_metadata_tag_type(tag);
        e.count = values.size();
        const uint8_t* data = reinterpret_cast<const uint8_t*>(values.data());
        e.data.assign(data, data + values.size() * sizeof(T));
    }

    void erase(uint32_t tag) { mEntries.erase(tag); }

    std::vector<int32_t> tags() const {
        std::vector<int32_t> out;
        for (const auto& e : mEntries) out.push_back(e.first);
        return out;
    }

    camera_metadata_t* build() const {
        size_t data = 0;
        for (const auto& e : mEntries) {
            data += calculate_camera_metadata_entry_data_size(e.second.type, e.second.count);
        }
        camera_metadata_t* out = allocate_camera_metadata(mEntries.size(), data);
        if (!out) return nullptr;
        for (const auto& e : mEntries) {
            if (add_camera_metadata_entry(out, e.first, e.second.data.data(), e.second.count)) {
                ALOGE("%s: adding %#x failed", __func__, e.first);
            }
        }
        sort_camera_metadata(out);
        return out;
    }

  private:
    struct Entry {
        uint8_t type;
        size_t count;
        std::vector<uint8_t> data;
    };
    std::map<uint32_t, Entry> mEntries;
};

/* Request controls the stock HAL implements, as far as its metadata shows. */
const uint32_t kRequestKeys[] = {
        ANDROID_COLOR_CORRECTION_MODE,
        ANDROID_CONTROL_AE_ANTIBANDING_MODE,
        ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
        ANDROID_CONTROL_AE_LOCK,
        ANDROID_CONTROL_AE_MODE,
        ANDROID_CONTROL_AE_REGIONS,
        ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
        ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
        ANDROID_CONTROL_AF_MODE,
        ANDROID_CONTROL_AF_REGIONS,
        ANDROID_CONTROL_AF_TRIGGER,
        ANDROID_CONTROL_AWB_LOCK,
        ANDROID_CONTROL_AWB_MODE,
        ANDROID_CONTROL_AWB_REGIONS,
        ANDROID_CONTROL_CAPTURE_INTENT,
        ANDROID_CONTROL_EFFECT_MODE,
        ANDROID_CONTROL_MODE,
        ANDROID_CONTROL_SCENE_MODE,
        ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
        ANDROID_EDGE_MODE,
        ANDROID_FLASH_MODE,
        ANDROID_JPEG_GPS_COORDINATES,
        ANDROID_JPEG_GPS_PROCESSING_METHOD,
        ANDROID_JPEG_GPS_TIMESTAMP,
        ANDROID_JPEG_ORIENTATION,
        ANDROID_JPEG_QUALITY,
        ANDROID_JPEG_THUMBNAIL_QUALITY,
        ANDROID_JPEG_THUMBNAIL_SIZE,
        ANDROID_LENS_APERTURE,
        ANDROID_LENS_FOCAL_LENGTH,
        ANDROID_LENS_FOCUS_DISTANCE,
        ANDROID_LENS_OPTICAL_STABILIZATION_MODE,
        ANDROID_NOISE_REDUCTION_MODE,
        ANDROID_REQUEST_ID,
        ANDROID_SCALER_CROP_REGION,
        ANDROID_SENSOR_EXPOSURE_TIME,
        ANDROID_SENSOR_FRAME_DURATION,
        ANDROID_SENSOR_SENSITIVITY,
        ANDROID_STATISTICS_FACE_DETECT_MODE,
        ANDROID_TONEMAP_MODE,
};

/* Dynamic metadata it reports in addition to the controls it echoes back. */
const uint32_t kResultOnlyKeys[] = {
        ANDROID_CONTROL_AE_STATE,
        ANDROID_CONTROL_AF_STATE,
        ANDROID_CONTROL_AWB_STATE,
        ANDROID_LENS_STATE,
        ANDROID_REQUEST_PIPELINE_DEPTH,
        ANDROID_SENSOR_TIMESTAMP,
        ANDROID_STATISTICS_FACE_IDS,
        ANDROID_STATISTICS_FACE_LANDMARKS,
        ANDROID_STATISTICS_FACE_RECTANGLES,
        ANDROID_STATISTICS_FACE_SCORES,
};

void addConfigurations(std::vector<int32_t>* configs, std::vector<int64_t>* minDurations,
                       std::vector<int64_t>* stalls, int32_t format,
                       const std::vector<int32_t>& sizes, const std::vector<int64_t>& durations,
                       bool stalling) {
    for (size_t i = 0; i + 1 < sizes.size(); i += 2) {
        int64_t duration = i / 2 < durations.size() ? durations[i / 2] : 0;
        configs->insert(configs->end(),
                        {format, sizes[i], sizes[i + 1],
                         ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT});
        minDurations->insert(minDurations->end(), {format, sizes[i], sizes[i + 1], duration});
        stalls->insert(stalls->end(), {format, sizes[i], sizes[i + 1], stalling ? duration : 0});
    }
}

}  // namespace

camera_metadata_t* buildStaticMetadata(const camera_metadata_t* stock, int facing,
                                       bool hasFlash) {
    Builder b(stock);

    // The stock HAL knows no flash; the wrapper drives it as a torch only.
    b.set(ANDROID_FLASH_INFO_AVAILABLE,
          std::vector<uint8_t>{static_cast<uint8_t>(hasFlash ? ANDROID_FLASH_INFO_AVAILABLE_TRUE
                                                             : ANDROID_FLASH_INFO_AVAILABLE_FALSE)});
    if (hasFlash) {
        auto aeModes = b.get<uint8_t>(ANDROID_CONTROL_AE_AVAILABLE_MODES);
        aeModes.push_back(ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH);
        aeModes.push_back(ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH);
        b.set(ANDROID_CONTROL_AE_AVAILABLE_MODES, aeModes);
    }

    /*
     * The stock HAL takes facing from nvcamera.conf for camera_info, but its
     * static metadata says BACK for every camera, and the framework believes
     * the metadata.
     */
    b.set(ANDROID_LENS_FACING, std::vector<uint8_t>{static_cast<uint8_t>(
            facing == CAMERA_FACING_FRONT ? ANDROID_LENS_FACING_FRONT
                                          : ANDROID_LENS_FACING_BACK)});

    /*
     * Device 3.2 replaced the per-kind size and duration lists with stream
     * configurations. RAW16 is left out: nothing backs a RAW capability.
     */
    if (!b.has(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS)) {
        std::vector<int32_t> configs;
        std::vector<int64_t> minDurations, stalls;
        auto processedSizes = b.get<int32_t>(ANDROID_SCALER_AVAILABLE_PROCESSED_SIZES);
        auto processedDurations = b.get<int64_t>(ANDROID_SCALER_AVAILABLE_PROCESSED_MIN_DURATIONS);
        for (int32_t format : b.get<int32_t>(ANDROID_SCALER_AVAILABLE_FORMATS)) {
            if (format == ANDROID_SCALER_AVAILABLE_FORMATS_BLOB) {
                addConfigurations(&configs, &minDurations, &stalls, format,
                                  b.get<int32_t>(ANDROID_SCALER_AVAILABLE_JPEG_SIZES),
                                  b.get<int64_t>(ANDROID_SCALER_AVAILABLE_JPEG_MIN_DURATIONS),
                                  true);
            } else if (format != ANDROID_SCALER_AVAILABLE_FORMATS_RAW16) {
                addConfigurations(&configs, &minDurations, &stalls, format, processedSizes,
                                  processedDurations, false);
            }
        }
        b.set(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, configs);
        b.set(ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, minDurations);
        b.set(ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, stalls);
    }
    for (uint32_t tag : {ANDROID_SCALER_AVAILABLE_FORMATS, ANDROID_SCALER_AVAILABLE_JPEG_SIZES,
                         ANDROID_SCALER_AVAILABLE_JPEG_MIN_DURATIONS,
                         ANDROID_SCALER_AVAILABLE_PROCESSED_SIZES,
                         ANDROID_SCALER_AVAILABLE_PROCESSED_MIN_DURATIONS,
                         ANDROID_SCALER_AVAILABLE_RAW_SIZES,
                         ANDROID_SCALER_AVAILABLE_RAW_MIN_DURATIONS}) {
        b.erase(tag);
    }

    // 3.2 counts regions per routine (AE, AWB, AF); 3.0 gave one count for all.
    auto maxRegions = b.get<int32_t>(ANDROID_CONTROL_MAX_REGIONS);
    if (maxRegions.size() == 1) {
        b.set(ANDROID_CONTROL_MAX_REGIONS,
              std::vector<int32_t>{maxRegions[0], maxRegions[0], maxRegions[0]});
    }

    // The stock HAL sends a partial result (3A state) before the final one.
    auto quirk = b.get<uint8_t>(ANDROID_QUIRKS_USE_PARTIAL_RESULT);
    int32_t partialCount = !quirk.empty() && quirk[0] ? 2 : 1;
    b.erase(ANDROID_QUIRKS_USE_PARTIAL_RESULT);
    b.set(ANDROID_REQUEST_PARTIAL_RESULT_COUNT, std::vector<int32_t>{partialCount});

    /*
     * It claims FULL, which 3.2 defines far beyond what a 3.0 HAL offers; it
     * meets LIMITED.
     */
    b.set(ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL,
          std::vector<uint8_t>{ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED});
    if (!b.has(ANDROID_REQUEST_AVAILABLE_CAPABILITIES)) {
        b.set(ANDROID_REQUEST_AVAILABLE_CAPABILITIES,
              std::vector<uint8_t>{ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE});
    }
    if (!b.has(ANDROID_SYNC_MAX_LATENCY)) {
        b.set(ANDROID_SYNC_MAX_LATENCY, std::vector<int32_t>{ANDROID_SYNC_MAX_LATENCY_UNKNOWN});
    }
    if (!b.has(ANDROID_REQUEST_PIPELINE_MAX_DEPTH)) {
        b.set(ANDROID_REQUEST_PIPELINE_MAX_DEPTH, std::vector<uint8_t>{4});
    }
    if (!b.has(ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS)) {
        // raw, processed (non-stalling), stalling
        b.set(ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS, std::vector<int32_t>{0, 3, 1});
    }
    // Added after 3.0; CameraX needs it to pick a timebase for video.
    if (!b.has(ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE)) {
        b.set(ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE,
              std::vector<uint8_t>{ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN});
    }
    if (!b.has(ANDROID_SCALER_CROPPING_TYPE)) {
        b.set(ANDROID_SCALER_CROPPING_TYPE,
              std::vector<uint8_t>{ANDROID_SCALER_CROPPING_TYPE_CENTER_ONLY});
    }

    if (!b.has(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS)) {
        std::vector<int32_t> request(std::begin(kRequestKeys), std::end(kRequestKeys));
        std::vector<int32_t> result = request;
        result.insert(result.end(), std::begin(kResultOnlyKeys), std::end(kResultOnlyKeys));
        b.set(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, request);
        b.set(ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, result);
    }
    // Last, so that it lists everything above as well.
    b.erase(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS);
    std::vector<int32_t> keys = b.tags();
    keys.push_back(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS);
    b.set(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, keys);

    return b.build();
}

}  // namespace yellowstone
