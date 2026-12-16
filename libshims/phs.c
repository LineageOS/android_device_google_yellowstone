/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Stand-in for the stock libphs.so, the client side of NVIDIA's power
 * hinting service (ussrd). Every GL, CUDA and camera user registers with
 * the service on first use. ussrd's binder stubs build KitKat-sized
 * android::Parcels, so the larger Parcel of newer releases overruns their
 * stack slots, and ussrd crashes on every registration while the client
 * waits for its reply.
 *
 * The hints are optional, so accept them and drop them here.
 */

#define STUB_OK(name) \
    int name(void) { return 0; }

STUB_OK(NvCancelThroughputHints)
STUB_OK(NvPHSCancelThroughputHints)
STUB_OK(NvPHSMuteHintType)
STUB_OK(NvPHSMuteUsecases)
STUB_OK(NvPHSSendThroughputHints)
STUB_OK(NvPHSSetThrottle)
STUB_OK(NvPHSUnmuteHintType)
STUB_OK(NvPHSUnmuteUsecases)
STUB_OK(NvVaSendThroughputHints)

/* The channel to the service is never open. */
int NvPHSIsChannelOpen(void) {
    return 0;
}

/* There is no service to read parameters from. */
int NvPHSReadProcessParameter(void) {
    return -1;
}

int NvPHSReadSystemParameter(void) {
    return -1;
}
