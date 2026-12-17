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
if [[ ! -d "${MY_DIR}" ]]; then MY_DIR="${PWD}"; fi

ANDROID_ROOT="${MY_DIR}/../../.."

HELPER="${ANDROID_ROOT}/tools/extract-utils/extract_utils.sh"
if [ ! -f "${HELPER}" ]; then
    echo "Unable to find helper script at ${HELPER}"
    exit 1
fi
source "${HELPER}"

# Default to sanitizing the vendor folder before extraction
CLEAN_VENDOR=true

KANG=
SECTION=

while [ "${#}" -gt 0 ]; do
    case "${1}" in
        -n | --no-cleanup )
                CLEAN_VENDOR=false
                ;;
        -k | --kang )
                KANG="--kang"
                ;;
        -s | --section )
                SECTION="${2}"; shift
                CLEAN_VENDOR=false
                ;;
        * )
                SRC="${1}"
                ;;
    esac
    shift
done

if [ -z "${SRC}" ]; then
    SRC="adb"
fi

PATCHELF_0_18="${PATCHELF_0_18:-patchelf}"

function blob_fixup() {
    case "${1}" in
        lib/libmplmpu.so|lib/librm31080.so|lib/sensors.tegra.so|vendor/lib/camera-kk/camera.tegra.so|vendor/lib/camera-kk/libcuda.so|vendor/lib/camera-kk/libnvcamerahdr.so|vendor/lib/camera-kk/libnvcamerahdr_v3.so|vendor/lib/camera-kk/libnvddk_2d_v2.so|vendor/lib/camera-kk/libnvisp_v3.so|vendor/lib/camera-kk/libnvmm_camera_v3.so|vendor/lib/camera-kk/libnvmm_utils.so|vendor/lib/camera-kk/libnvodm_imager.so|vendor/lib/camera-kk/libnvos.so|vendor/lib/camera-kk/libopencv24_tegra.so|vendor/lib/egl/libEGL_tegra.so|vendor/lib/libWVStreamControlAPI_L1.so|vendor/lib/libcuda.so|vendor/lib/libglcore.so|vendor/lib/libnvcamerahdr.so|vendor/lib/libnvcamerahdr_v3.so|vendor/lib/libnvcameratools.so|vendor/lib/libnvglsi.so|vendor/lib/libnvisp_v3.so|vendor/lib/libnvmm_camera_v3.so|vendor/lib/libnvrmapi_tegra.so)
            grep -q libw.so "${2}" || { sed -i -E 's/__aeabi_(ldivmod|uldivmod|d2lz|d2ulz|l2d|ul2d|f2lz|f2ulz|l2f|ul2f)\x00/s_aeabi_\1\x00/g' "${2}"; "${PATCHELF_0_18}" --add-needed libw.so "${2}"; }
            ;;&
        vendor/lib/libglcore.so)
            grep -q haxprintf "${2}" || sed -i -e 's/libc\.so/libs.so/g' -e 's/\(pthread_create.\)libs\.so/\1libc.so/' -e 's/vsnprintf/haxprintf/g' -e 's/__haxprintf/__vsnprintf/g' "${2}"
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
        vendor/bin/glgps_nvidiaTegra2android)
            grep -q libsensor.so "${2}" || "${PATCHELF_0_18}" --add-needed libsensor.so "${2}"
            grep -q libshim_gps.so "${2}" || "${PATCHELF_0_18}" --add-needed libshim_gps.so "${2}"
            ;;
        vendor/lib/libril-icera.so)
            grep -q libcutils_shim.so "${2}" || "${PATCHELF_0_18}" --add-needed libcutils_shim.so "${2}"
            ;;
        vendor/lib/libnvRSDriver.so)
            grep -q libshim_ui.so "${2}" || "${PATCHELF_0_18}" --add-needed libshim_ui.so "${2}"
            ;;
        vendor/lib/hw/audio.primary.tegra.so)
            # Skip the dump hook its device never sets, which dumpsys crashes on
            sed -i 's/\x48\x10\x90\xe5\x09\x00\xa0\xe1\x31\xff\x2f\xe1/\x48\x10\x90\xe5\x09\x00\xa0\xe1\x00\xf0\x20\xe3/' "${2}"
            ;;
        vendor/lib/camera-kk/libnvgr.so|vendor/lib/camera-kk/libnvmm_camera_v3.so)
            grep -q libshim_camera.so "${2}" || "${PATCHELF_0_18}" --add-needed libshim_camera.so "${2}"
            ;;
        vendor/lib/camera-kk/libpowerservice_client.so)
            grep -q libshim_binder.so "${2}" || "${PATCHELF_0_18}" --add-needed libshim_binder.so "${2}"
            ;;
        vendor/lib/libprotobuf-cpp-full-v23.so)
            "${PATCHELF_0_18}" --set-soname libprotobuf-cpp-full-v23.so "${2}"
            ;;
        vendor/lib/mediadrm/libwvdrmengine.so)
            "${PATCHELF_0_18}" --replace-needed libprotobuf-cpp-lite.so libprotobuf-cpp-full-v23.so "${2}"
            ;;
    esac
}

# Initialize the helper
setup_vendor "${DEVICE}" "${VENDOR}" "${ANDROID_ROOT}" false "${CLEAN_VENDOR}"

extract "${MY_DIR}/proprietary-files.txt" "${SRC}" "${KANG}" --section "${SECTION}"

"${MY_DIR}/setup-makefiles.sh"
