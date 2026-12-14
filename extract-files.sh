#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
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
        -k | --kang )           KANG="--kang"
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

PATCHELF_0_18="${PATCHELF_0_18:-patchelf}"

function blob_fixup() {
    case "${1}" in
        lib/libmplmpu.so|vendor/lib/libnvcamerahdr_v3.so)
            grep -q libw.so "${2}" || "${PATCHELF_0_18}" --replace-needed libm.so libw.so "${2}"
            ;;
        vendor/lib/camera-kk/camera.tegra.so)
            "${PATCHELF_0_18}" --replace-needed libcamera_client.so libshim_camera.so "${2}"
            "${PATCHELF_0_18}" --remove-needed libcameraservice.so --remove-needed libmedia.so "${2}"
            grep -q shim_nvgr_get_surfaces "${2}" || "${PATCHELF_0_18}" --rename-dynamic-symbols <(printf 'nvgr_get_surfaces shim_nvgr_get_surfaces\nnvgr_inc_write_count shim_nvgr_inc_write_count\n') "${2}"
            grep -q libshim_nvgr.so "${2}" || "${PATCHELF_0_18}" --add-needed libshim_nvgr.so "${2}"
            ;;
        vendor/lib/camera-kk/libnvos.so)
            grep -q nvos_shim_cond_timedwait "${2}" || "${PATCHELF_0_18}" --rename-dynamic-symbols <(echo 'pthread_cond_timedwait nvos_shim_cond_timedwait') "${2}"
            grep -q libshim_nvos.so "${2}" || "${PATCHELF_0_18}" --add-needed libshim_nvos.so "${2}"
            ;;
        vendor/lib/camera-kk/libnvgr.so|vendor/lib/camera-kk/libnvmm_camera_v3.so)
            grep -q libshim_camera.so "${2}" || "${PATCHELF_0_18}" --add-needed libshim_camera.so "${2}"
            ;;
    esac
}

# Initialize the helper
setup_vendor "$DEVICE" "$VENDOR" "$LINEAGE_ROOT" false "$CLEAN_VENDOR"

extract "$MY_DIR"/proprietary-files.txt "$SRC" ${KANG} --section "${SECTION}"

BLOB_ROOT="$LINEAGE_ROOT"/vendor/"$VENDOR"/"$DEVICE"/proprietary

"$MY_DIR"/setup-makefiles.sh
