/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * android::GraphicBufferMapper::lock() without the outBytesPerPixel and
 * outBytesPerStride arguments that R added, for libnvRSDriver.so.
 */

#include <ui/GraphicBufferMapper.h>
#include <ui/Rect.h>

using namespace android;

extern "C" status_t _ZN7android19GraphicBufferMapper4lockEPK13native_handlejRKNS_4RectEPPv(
        GraphicBufferMapper* self, buffer_handle_t handle, uint32_t usage, const Rect& bounds,
        void** vaddr) {
    return self->lock(handle, usage, bounds, vaddr, nullptr, nullptr);
}
