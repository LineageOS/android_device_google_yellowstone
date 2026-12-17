/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Stand-in for the stock libnvcpl.so. Its functions query the "nvcpl"
 * binder service, which is not shipped, through an android::Parcel
 * sized for KitKat. The larger Parcel of newer releases overruns that
 * stack slot. Every query fails without the service, so fail them all
 * here with the error the stock library returns.
 */

#define NV_CPL_ERR_NOT_FOUND 0x30006

#define STUB(name) \
    int name(void) { return NV_CPL_ERR_NOT_FOUND; }

STUB(NvCplGetAppProfileSettingInt)
STUB(NvCplGetAppProfileSettingString)
STUB(NvCplGetAppProfileSettingStringLength)
STUB(NvCplGetOpenGlAppProfileSettingInt)
STUB(NvCplGetOpenGlAppProfileSettingString)
STUB(NvCplGetOpenGlAppProfileSettingStringLength)
STUB(NvCplInject)
STUB(NvToolsApiCommonGetPmQoSValue)
STUB(NvToolsApiCommonSetPmQoSValue)
STUB(NvToolsApiCommonSetSysProperty)
