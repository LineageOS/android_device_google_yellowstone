#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

INSTALLED_DTBIMAGE_TARGET := $(PRODUCT_OUT)/dtb.img
$(INSTALLED_DTBIMAGE_TARGET): TARGET_KERNEL_BINARIES | $(ACP)
	echo -e ${CL_GRN}"Building DTBs"${CL_RST}
	cat $(shell find $(PRODUCT_OUT)/obj/KERNEL_OBJ/arch/arm/boot/dts/** -type f -name "tegra124-yellowstone.dtb" | sort) > $@
	$(call add-radio-file,$(INSTALLED_DTBIMAGE_TARGET))

ALL_DEFAULT_INSTALLED_MODULES += $(INSTALLED_DTBIMAGE_TARGET)
ALL_MODULES.$(LOCAL_MODULE).INSTALLED += $(INSTALLED_DTBIMAGE_TARGET)

.PHONY: dtbimage
dtbimage: $(INSTALLED_DTBIMAGE_TARGET)
