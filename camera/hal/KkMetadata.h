/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <unordered_map>
#include <vector>

#include <system/camera_metadata.h>

namespace yellowstone {

/*
 * Converts camera metadata between the stock HAL and the framework.
 *
 * The stock HAL runs on the KitKat libcamera_metadata, whose tags are numbered
 * differently from Pie's (and whose buffers have an older header), so its
 * buffers may only be touched through that library: this class calls it
 * through the handle of the copy loaded in the stock HAL's namespace, and maps
 * tags between the two by name. Tags that have no counterpart, a different
 * type, or are vendor tags are dropped.
 */
class KkMetadata {
  public:
    bool init(void* kkLibHandle);

    /* Both return a new buffer, or nullptr; free them with the matching free. */
    camera_metadata_t* toPie(const camera_metadata_t* kk) const;
    camera_metadata_t* toKk(const camera_metadata_t* pie) const;
    void freeKk(camera_metadata_t* kk) const;

  private:
    struct Api {
        camera_metadata_t* (*allocate)(size_t entries, size_t data);
        void (*free)(camera_metadata_t*);
        size_t (*getEntryCount)(const camera_metadata_t*);
        int (*getEntry)(camera_metadata_t*, size_t index, camera_metadata_entry_t*);
        int (*addEntry)(camera_metadata_t*, uint32_t tag, const void* data, size_t count);
        size_t (*entryDataSize)(uint8_t type, size_t count);
        const char* (*sectionName)(uint32_t tag);
        const char* (*tagName)(uint32_t tag);
        int (*tagType)(uint32_t tag);
        const char** sectionNames;
        unsigned int (*sectionBounds)[2];
    };

    struct Mapping {
        uint32_t tag;
        uint8_t type;
    };

    Api mKk = {};
    std::unordered_map<uint32_t, Mapping> mKkToPie;
    std::unordered_map<uint32_t, Mapping> mPieToKk;
};

}  // namespace yellowstone
