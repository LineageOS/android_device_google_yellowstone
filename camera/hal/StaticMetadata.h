/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <system/camera_metadata.h>

namespace yellowstone {

/*
 * Builds the device 3.2 static metadata from the stock HAL's, already
 * converted to the framework's tags, for a camera facing as camera_info
 * says (CAMERA_FACING_*) and with the flash unit hasFlash says. Returns a
 * new buffer, or nullptr.
 */
camera_metadata_t* buildStaticMetadata(const camera_metadata_t* stock, int facing,
                                       bool hasFlash);

}  // namespace yellowstone
