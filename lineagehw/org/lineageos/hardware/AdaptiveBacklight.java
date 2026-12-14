/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.hardware;

import org.lineageos.internal.util.FileUtils;

/**
 * NVIDIA SmartDimmer adaptive backlight implementation
 *
 * {@link frameworks/opt/hardware/src/org/cyanogenmod/hardware/AdaptiveBacklight.java}
 */
public class AdaptiveBacklight {

    private static final String SMARTDIMMER_SYSFS =
            "/sys/devices/platform/host1x/tegradc.0/smartdimmer/enable";

    public static boolean isSupported() {
        return true;
    }

    public static boolean isEnabled() {
        try {
            String value = FileUtils.readOneLine(SMARTDIMMER_SYSFS);
            if (value == null) {
                return false;
            }
            return Integer.parseInt(value) == 1;
        } catch (NumberFormatException nfex) {
            return false;
        }
    }

    public static boolean setEnabled(boolean status) {
        return FileUtils.writeLine(SMARTDIMMER_SYSFS, status ? "1" : "0");
    }

}
