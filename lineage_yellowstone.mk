#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Inherit common device specific configuration
$(call inherit-product, device/google/yellowstone/device.mk)

# Inherit makefile to set shipping API level
$(call inherit-product, $(SRC_TARGET_DIR)/product/product_launched_with_k.mk)

# Inherit AOSP base configuration
$(call inherit-product, $(SRC_TARGET_DIR)/product/aosp_base.mk)

# Inherit common Lineage configuration for tablets
$(call inherit-product, vendor/lineage/config/common_full_tablet_wifionly.mk)

# Boot Animtion
TARGET_BOOTANIMATION_HALF_RES := true

# Inherit common Lineage configuration for telephony devices
$(call inherit-product, vendor/lineage/config/telephony.mk)

# Boot Animation
TARGET_SCREEN_HEIGHT := 1920
TARGET_SCREEN_WIDTH := 1200

PRODUCT_NAME := lineage_yellowstone
PRODUCT_DEVICE := yellowstone
PRODUCT_BRAND := google
PRODUCT_MODEL := Project Tango Tablet Development Kit
PRODUCT_MANUFACTURER := Google

PRODUCT_GMS_CLIENTID_BASE := android-google

# Device Fingerprint
BUILD_FINGERPRINT := google/tango/yellowstone:4.4.2/KOT49H.161129/161129002:user/release-keys

PRODUCT_BUILD_PROP_OVERRIDES += \
    PRODUCT_NAME=tango \
    PRIVATE_BUILD_DESC="ardbeg-user 4.4.2 KOT49H.161129 161129002 release-keys"

# Inherit Proprietary Vendor Blobs
$(call inherit-product-if-exists, vendor/google/yellowstone/yellowstone-vendor.mk)

# Require all requested packages to exist
$(call enforce-product-packages-exist, \
    android.hidl.memory@1.0-impl.vendor \
    Browser2 \
    Calendar \
    Email \
    Exchange2 \
    fonts_customization.xml \
    Launcher3QuickStep \
    Music \
    MusicFX \
    product_manifest.xml \
    QuickSearchBox \
    vndk_apex_snapshot_package)
