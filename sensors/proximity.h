/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <hardware/hardware.h>

/*
 * A sensors module for the IQS253 capacitive proximity sensor, which the
 * stock HAL does not expose. Returns nullptr if the sensor is not present.
 */
hw_module_t* proximity_get_module();
