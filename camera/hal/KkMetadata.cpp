/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "CameraWrapper"

#include "KkMetadata.h"

#include <dlfcn.h>

#include <string>

#include <log/log.h>

namespace yellowstone {

namespace {

/* The KitKat libcamera_metadata has 26 sections (through android.sync). */
constexpr unsigned int kKkSectionCount = 26;

template <typename T>
bool lookup(void* handle, const char* name, T* out) {
    *out = reinterpret_cast<T>(dlsym(handle, name));
    if (!*out) ALOGE("stock libcamera_metadata has no %s", name);
    return *out != nullptr;
}

std::string fullName(const char* section, const char* tag) {
    return std::string(section) + "." + tag;
}

}  // namespace

bool KkMetadata::init(void* handle) {
    if (!lookup(handle, "allocate_camera_metadata", &mKk.allocate) ||
        !lookup(handle, "free_camera_metadata", &mKk.free) ||
        !lookup(handle, "get_camera_metadata_entry_count", &mKk.getEntryCount) ||
        !lookup(handle, "get_camera_metadata_entry", &mKk.getEntry) ||
        !lookup(handle, "add_camera_metadata_entry", &mKk.addEntry) ||
        !lookup(handle, "calculate_camera_metadata_entry_data_size", &mKk.entryDataSize) ||
        !lookup(handle, "get_camera_metadata_section_name", &mKk.sectionName) ||
        !lookup(handle, "get_camera_metadata_tag_name", &mKk.tagName) ||
        !lookup(handle, "get_camera_metadata_tag_type", &mKk.tagType) ||
        !lookup(handle, "camera_metadata_section_names", &mKk.sectionNames) ||
        !lookup(handle, "camera_metadata_section_bounds", &mKk.sectionBounds)) {
        return false;
    }

    std::unordered_map<std::string, uint32_t> pieTags;
    for (unsigned int s = 0; s < ANDROID_SECTION_COUNT; s++) {
        for (uint32_t tag = camera_metadata_section_bounds[s][0];
             tag < camera_metadata_section_bounds[s][1]; tag++) {
            const char* name = get_camera_metadata_tag_name(tag);
            if (name) pieTags[fullName(camera_metadata_section_names[s], name)] = tag;
        }
    }

    for (unsigned int s = 0; s < kKkSectionCount; s++) {
        for (uint32_t kkTag = mKk.sectionBounds[s][0]; kkTag < mKk.sectionBounds[s][1];
             kkTag++) {
            const char* name = mKk.tagName(kkTag);
            if (!name) continue;
            std::string full = fullName(mKk.sectionNames[s], name);
            auto it = pieTags.find(full);
            if (it == pieTags.end()) {
                ALOGV("%s (%#x) has no framework counterpart", full.c_str(), kkTag);
                continue;
            }
            int kkType = mKk.tagType(kkTag);
            int pieType = get_camera_metadata_tag_type(it->second);
            if (kkType != pieType) {
                ALOGW("%s changed type (%d -> %d); dropping it", full.c_str(), kkType, pieType);
                continue;
            }
            mKkToPie[kkTag] = {it->second, (uint8_t)kkType};
            mPieToKk[it->second] = {kkTag, (uint8_t)kkType};
        }
    }

    ALOGI("mapped %zu stock metadata tags", mKkToPie.size());
    return !mKkToPie.empty();
}

camera_metadata_t* KkMetadata::toPie(const camera_metadata_t* kk) const {
    if (!kk) return nullptr;

    camera_metadata_t* src = const_cast<camera_metadata_t*>(kk);
    size_t count = mKk.getEntryCount(kk);
    std::vector<camera_metadata_entry_t> entries;
    entries.reserve(count);
    size_t dataSize = 0;

    for (size_t i = 0; i < count; i++) {
        camera_metadata_entry_t e;
        if (mKk.getEntry(src, i, &e)) continue;
        auto it = mKkToPie.find(e.tag);
        if (it == mKkToPie.end() || it->second.type != e.type) {
            ALOGV("dropping stock tag %#x", e.tag);
            continue;
        }
        e.tag = it->second.tag;
        dataSize += calculate_camera_metadata_entry_data_size(e.type, e.count);
        entries.push_back(e);
    }

    camera_metadata_t* out = allocate_camera_metadata(entries.size(), dataSize);
    if (!out) return nullptr;
    for (const auto& e : entries) {
        if (add_camera_metadata_entry(out, e.tag, e.data.u8, e.count)) {
            ALOGE("%s: adding %#x failed", __func__, e.tag);
        }
    }
    return out;
}

camera_metadata_t* KkMetadata::toKk(const camera_metadata_t* pie) const {
    if (!pie) return nullptr;

    camera_metadata_t* src = const_cast<camera_metadata_t*>(pie);
    size_t count = get_camera_metadata_entry_count(pie);
    std::vector<camera_metadata_entry_t> entries;
    entries.reserve(count);
    size_t dataSize = 0;

    for (size_t i = 0; i < count; i++) {
        camera_metadata_entry_t e;
        if (get_camera_metadata_entry(src, i, &e)) continue;
        auto it = mPieToKk.find(e.tag);
        if (it == mPieToKk.end() || it->second.type != e.type) continue;
        e.tag = it->second.tag;
        dataSize += mKk.entryDataSize(e.type, e.count);
        entries.push_back(e);
    }

    camera_metadata_t* out = mKk.allocate(entries.size(), dataSize);
    if (!out) return nullptr;
    for (const auto& e : entries) {
        if (mKk.addEntry(out, e.tag, e.data.u8, e.count)) {
            ALOGE("%s: adding %#x failed", __func__, e.tag);
        }
    }
    return out;
}

void KkMetadata::freeKk(camera_metadata_t* kk) const {
    if (kk) mKk.free(kk);
}

}  // namespace yellowstone
