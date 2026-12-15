#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

INSTALLED_DTBIMAGE_TARGET := $(PRODUCT_OUT)/dtb.img
$(INSTALLED_DTBIMAGE_TARGET): $(PRODUCT_OUT)/kernel
	echo -e ${CL_GRN}"Building DTBs"${CL_RST}
	cp $(PRODUCT_OUT)/obj/KERNEL_OBJ/arch/arm/boot/dts/tegra124-yellowstone.dtb $@
	$(call add-radio-file,$(INSTALLED_DTBIMAGE_TARGET))

ALL_DEFAULT_INSTALLED_MODULES += $(INSTALLED_DTBIMAGE_TARGET)
ALL_MODULES.$(LOCAL_MODULE).INSTALLED += $(INSTALLED_DTBIMAGE_TARGET)

.PHONY: dtbimage
dtbimage: $(INSTALLED_DTBIMAGE_TARGET)
