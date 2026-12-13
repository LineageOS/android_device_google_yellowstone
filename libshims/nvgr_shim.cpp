/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * nvgr for the KitKat camera HAL, on buffers from the current gralloc.
 *
 * The HAL reads the NvRmSurfaces of its output buffers with
 * nvgr_get_surfaces(). The stock libnvgr it runs with only understands
 * KitKat buffer handles, and the current NvRmSurface is larger (ColorFormat
 * and pBase grew to 64 bits and moved, Size was added). Its two nvgr imports are
 * renamed to the functions here, which ask the current libnvgr (passed in by
 * the camera wrapper, from the default linker namespace) and convert.
 *
 * Memory handles are nvmap handle fds for both, so hMem carries over as is.
 * Color formats were renumbered, so they are translated for the formats
 * gralloc gives camera buffers.
 */

#define LOG_TAG "nvgr_shim"

#include <stdint.h>
#include <string.h>

#include <mutex>
#include <unordered_map>

#include <cutils/native_handle.h>
#include <log/log.h>

namespace {

constexpr int kMaxSurfaces = 3;

/* NvRmSurface as the KitKat libraries know it. */
struct KkSurface {
    uint32_t width;
    uint32_t height;
    uint32_t colorFormat;
    uint32_t layout;
    uint32_t pitch;
    uint32_t hMem;
    uint32_t offset;
    void* pBase;
    uint32_t kind;
    uint32_t blockHeightLog2;
    uint32_t displayScanFormat;
    uint32_t secondFieldOffset;
};
static_assert(sizeof(KkSurface) == 48, "KitKat NvRmSurface is 48 bytes");

/* NvRmSurface as the current libnvgr returns it. */
struct Surface {
    uint32_t width;
    uint32_t height;
    uint64_t colorFormat;
    uint32_t layout;
    uint32_t pitch;
    uint32_t hMem;
    uint32_t offset;
    uint32_t kind;
    uint32_t blockHeightLog2;
    uint32_t displayScanFormat;
    uint32_t secondFieldOffset;
    uint64_t pBase;
    uint64_t size;
    uint32_t reserved[4];
};
static_assert(sizeof(Surface) == 80, "current NvRmSurface is 80 bytes");

struct FormatMap {
    uint64_t current;
    uint32_t kk;
};

/* YUV planes in the BT.601 color space. */
constexpr FormatMap kFormats[] = {
        {0xa09200408ull, 0x08592004},  // Y8
        {0xa09040408ull, 0x08590404},  // U8
        {0xa08240408ull, 0x08582404},  // V8
        {0xa08440710ull, 0x1058440b},  // U8_V8
        {0xa080c0710ull, 0x10580c0b},  // V8_U8
};

uint32_t kkColorFormat(uint64_t format) {
    for (const auto& f : kFormats) {
        if (f.current == format) return f.kk;
    }
    ALOGE("unknown color format %#llx", (unsigned long long)format);
    return 0;  // NvColorFormat_Unspecified, which the HAL rejects
}

typedef void (*GetSurfacesFn)(buffer_handle_t, const Surface**, int*);
typedef void (*IncWriteCountFn)(buffer_handle_t);

GetSurfacesFn gGetSurfaces;
IncWriteCountFn gIncWriteCount;

/*
 * The HAL keeps using the surfaces after the call, and writes to them (it
 * records the format it produced), so each buffer keeps its own copy.
 */
struct Entry {
    int count;
    KkSurface surfaces[kMaxSurfaces];
    Surface source[kMaxSurfaces];
};

std::mutex gLock;
std::unordered_map<buffer_handle_t, Entry> gEntries;

bool sameBuffer(const Entry& e, const Surface* s, int count) {
    if (e.count != count) return false;
    for (int i = 0; i < count; i++) {
        if (e.source[i].hMem != s[i].hMem || e.source[i].offset != s[i].offset ||
            e.source[i].width != s[i].width || e.source[i].height != s[i].height) {
            return false;
        }
    }
    return true;
}

}  // namespace

extern "C" {

void yellowstone_nvgr_set_hooks(GetSurfacesFn getSurfaces, IncWriteCountFn incWriteCount) {
    gGetSurfaces = getSurfaces;
    gIncWriteCount = incWriteCount;
}

void shim_nvgr_get_surfaces(buffer_handle_t handle, const KkSurface** surfaces, int* count) {
    const Surface* src = nullptr;
    int n = 0;

    if (!gGetSurfaces) {
        ALOGE("%s: no nvgr hooks", __func__);
    } else {
        gGetSurfaces(handle, &src, &n);
    }
    if (n < 0 || n > kMaxSurfaces || (n && !src)) {
        ALOGE("%s: unexpected surface count %d", __func__, n);
        n = 0;
    }

    std::lock_guard<std::mutex> lock(gLock);
    Entry& e = gEntries[handle];
    if (!sameBuffer(e, src, n)) {
        memset(&e, 0, sizeof(e));
        e.count = n;
        for (int i = 0; i < n; i++) {
            const Surface& s = src[i];
            KkSurface& k = e.surfaces[i];
            k.width = s.width;
            k.height = s.height;
            k.colorFormat = kkColorFormat(s.colorFormat);
            k.layout = s.layout;
            k.pitch = s.pitch;
            k.hMem = s.hMem;
            k.offset = s.offset;
            k.pBase = (void*)(uintptr_t)s.pBase;
            k.kind = s.kind;
            k.blockHeightLog2 = s.blockHeightLog2;
            k.displayScanFormat = s.displayScanFormat;
            k.secondFieldOffset = s.secondFieldOffset;
            e.source[i] = s;
            ALOGV("%p[%d]: %ux%u fmt %#x layout %u pitch %u hMem %u offset %#x kind %u bh %u",
                  handle, i, k.width, k.height, k.colorFormat, k.layout, k.pitch, k.hMem,
                  k.offset, k.kind, k.blockHeightLog2);
        }
    }

    if (surfaces) *surfaces = e.surfaces;
    if (count) *count = e.count;
}

void shim_nvgr_inc_write_count(buffer_handle_t handle) {
    if (gIncWriteCount) gIncWriteCount(handle);
}

}  // extern "C"
