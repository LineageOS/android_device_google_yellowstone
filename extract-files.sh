#!/bin/bash
# Copyright (C) 2019 The LineageOS Project
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#      http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#

set -e

DEVICE=yellowstone
VENDOR=google

# Load extract_utils and do some sanity checks
MY_DIR="${BASH_SOURCE%/*}"
if [[ ! -d "$MY_DIR" ]]; then MY_DIR="$PWD"; fi

LINEAGE_ROOT="$MY_DIR"/../../..

HELPER="$LINEAGE_ROOT"/vendor/lineage/build/tools/extract_utils.sh
if [ ! -f "$HELPER" ]; then
    echo "Unable to find helper script at $HELPER"
    exit 1
fi
. "$HELPER"

while [ "$1" != "" ]; do
    case $1 in
        -n | --no-cleanup )     CLEAN_VENDOR=false
                                ;;
        -s | --section )        shift
                                SECTION=$1
                                CLEAN_VENDOR=false
                                ;;
        * )                     SRC=$1
                                ;;
    esac
    shift
done

if [ -z "$SRC" ]; then
    SRC=adb
fi

# Initialize the helper
setup_vendor "$DEVICE" "$VENDOR" "$LINEAGE_ROOT" false "$CLEAN_VENDOR"

extract "$MY_DIR"/proprietary-files.txt "$SRC" "$SECTION"
extract "$MY_DIR"/proprietary-files_yellowstone.txt "$SRC" "$SECTION"

BLOB_ROOT="$LINEAGE_ROOT"/vendor/"$VENDOR"/"$DEVICE"/proprietary

# The stock KitKat camera stack in vendor/lib/camera-kk needs a few fixups
# to run on this release. Each is checked first, so that blobs pulled from
# a running build, which already have them, are left alone.
PATCHELF="${PATCHELF:-patchelf}"
CAMERA_KK="$BLOB_ROOT"/vendor/lib/camera-kk

function has_needed() {
    "$PATCHELF" --print-needed "$1" | grep -qx "$2"
}

function has_import() {
    readelf -W --dyn-syms "$1" | awk '$7 == "UND" { print $8 }' | grep -qx "$2"
}

function fixup_camera_kk() {
    local HAL="$CAMERA_KK"/camera.tegra.so
    local MAP="$(mktemp)"

    if [ ! -f "$HAL" ]; then
        return
    fi
    if ! "$PATCHELF" --help 2>&1 | grep -q rename-dynamic-symbols; then
        echo "patchelf 0.18 or newer is needed for the camera blob fixups"
        exit 1
    fi

    # The KitKat camera service libraries: libshim_camera provides what the
    # HAL used from them.
    if has_needed "$HAL" libcamera_client.so; then
        "$PATCHELF" --replace-needed libcamera_client.so libshim_camera.so "$HAL"
    fi
    for LIB in libcameraservice.so libmedia.so; do
        if has_needed "$HAL" "$LIB"; then
            "$PATCHELF" --remove-needed "$LIB" "$HAL"
        fi
    done

    # Read buffers from the current gralloc through libshim_nvgr.
    if has_import "$HAL" nvgr_get_surfaces; then
        printf 'nvgr_get_surfaces shim_nvgr_get_surfaces\nnvgr_inc_write_count shim_nvgr_inc_write_count\n' > "$MAP"
        "$PATCHELF" --rename-dynamic-symbols "$MAP" "$HAL"
    fi
    if ! has_needed "$HAL" libshim_nvgr.so; then
        "$PATCHELF" --add-needed libshim_nvgr.so "$HAL"
    fi

    # libnvos hands pthread_cond_timedwait() unnormalized timespecs.
    if has_import "$CAMERA_KK"/libnvos.so pthread_cond_timedwait; then
        echo 'pthread_cond_timedwait nvos_shim_cond_timedwait' > "$MAP"
        "$PATCHELF" --rename-dynamic-symbols "$MAP" "$CAMERA_KK"/libnvos.so
    fi
    if ! has_needed "$CAMERA_KK"/libnvos.so libshim_nvos.so; then
        "$PATCHELF" --add-needed libshim_nvos.so "$CAMERA_KK"/libnvos.so
    fi

    # Symbols that later releases dropped from libcutils, libui and libgui.
    for LIB in libnvgr.so libnvmm_camera_v3.so; do
        if ! has_needed "$CAMERA_KK/$LIB" libshim_camera.so; then
            "$PATCHELF" --add-needed libshim_camera.so "$CAMERA_KK/$LIB"
        fi
    done

    rm -f "$MAP"
}

fixup_camera_kk

"$MY_DIR"/setup-makefiles.sh
