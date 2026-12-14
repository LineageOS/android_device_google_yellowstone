#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# sh_updater refuses firmware that is not 0600
[system/vendor/indelible/sensor_hub_tgt.bin]
mode: 0600
user: AID_ROOT
group: AID_ROOT
caps: 0
