/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "RilShim"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <log/log.h>
#include <telephony/ril.h>

/*
 * The Icera RIL (version 9) answers VOICE_REGISTRATION_STATE with the four
 * strings of the old format: state, LAC, CID and radio technology. Pie's
 * libril takes nothing but the fifteen of version 10 and later, and fails
 * every answer, so the framework never sees the modem register. Load the
 * Icera RIL from here and pad those answers to fifteen strings; the fields
 * it does not report stay null, which libril reads as their defaults.
 *
 * It also answers SIM_IO GET RESPONSE with the USIM FCP template as the card
 * sent it. The framework reads nothing but the 15 byte GSM answer, takes
 * every file for the wrong type and never loads the ICCID, so the SIM gets
 * no subscription. Rewrite those answers in the GSM format.
 */

namespace {

constexpr char kIceraRil[] = "libril-icera.so";
constexpr size_t kVoiceRegStrings = 15;
constexpr int kCommandGetResponse = 0xc0;

const RIL_Env* gEnv;
RIL_Env gShimEnv;
RIL_RadioFunctions gShimFunctions;
const RIL_RadioFunctions* gIceraFunctions;

struct Request {
    int request;
    int simIoCommand;
};

// The request of each token in flight.
std::mutex gRequestsLock;
std::unordered_map<RIL_Token, Request> gRequests;

void onRequest(int request, void* data, size_t dataLen, RIL_Token t) {
    Request r = {request, -1};
    if (request == RIL_REQUEST_SIM_IO && data && dataLen >= sizeof(RIL_SIM_IO_v6)) {
        r.simIoCommand = static_cast<RIL_SIM_IO_v6*>(data)->command;
    }
    {
        std::lock_guard<std::mutex> lock(gRequestsLock);
        gRequests[t] = r;
    }
    gIceraFunctions->onRequest(request, data, dataLen, t);
}

bool fromHex(const char* hex, std::vector<uint8_t>* out) {
    size_t len = strlen(hex);
    if (len % 2) return false;
    for (size_t i = 0; i < len; i += 2) {
        unsigned int byte;
        if (sscanf(hex + i, "%2x", &byte) != 1) return false;
        out->push_back(byte);
    }
    return true;
}

// Converts a USIM FCP template (TS 102 221 11.1.1.3) to the GSM GET RESPONSE
// answer of an EF (TS 51.011 9.2.1).
bool fcpToGsm(const char* fcpHex, std::string* gsmHex) {
    std::vector<uint8_t> fcp;
    if (!fromHex(fcpHex, &fcp) || fcp.size() < 2 || fcp[0] != 0x62) return false;

    size_t end = std::min(fcp.size(), static_cast<size_t>(fcp[1]) + 2);
    int descriptor = -1, recordLength = 0, records = 0, fileId = 0, size = -1;
    for (size_t i = 2; i + 2 <= end;) {
        uint8_t tag = fcp[i], len = fcp[i + 1];
        if (i + 2 + len > end) break;
        const uint8_t* v = fcp.data() + i + 2;
        switch (tag) {
            case 0x82:  // File descriptor
                if (len >= 1) descriptor = v[0];
                if (len >= 5) {
                    recordLength = (v[2] << 8) | v[3];
                    records = v[4];
                }
                break;
            case 0x83:  // File identifier
                if (len == 2) fileId = (v[0] << 8) | v[1];
                break;
            case 0x80:  // File size
                if (len >= 2) size = (v[len - 2] << 8) | v[len - 1];
                break;
        }
        i += 2 + len;
    }
    if (descriptor < 0 || (descriptor & 0x38) == 0x38) return false;  // Not an EF

    uint8_t structure;
    switch (descriptor & 0x07) {
        case 0x01: structure = 0x00; break;  // Transparent
        case 0x02: structure = 0x01; break;  // Linear fixed
        case 0x06: structure = 0x03; break;  // Cyclic
        default: return false;
    }
    if (size < 0) size = recordLength * records;

    const uint8_t gsm[15] = {
            0x00, 0x00,
            static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(size),
            static_cast<uint8_t>(fileId >> 8), static_cast<uint8_t>(fileId),
            0x04,              // EF
            0x00,
            0x00, 0x00, 0x00,  // Access conditions
            0x01,              // Not invalidated
            0x02,              // Length of what follows
            structure,
            static_cast<uint8_t>(recordLength),
    };
    char hex[sizeof(gsm) * 2 + 1];
    for (size_t i = 0; i < sizeof(gsm); i++) snprintf(hex + i * 2, 3, "%02X", gsm[i]);
    *gsmHex = hex;
    return true;
}

void onRequestComplete(RIL_Token t, RIL_Errno e, void* response, size_t responseLen) {
    Request r = {-1, -1};
    {
        std::lock_guard<std::mutex> lock(gRequestsLock);
        auto it = gRequests.find(t);
        if (it != gRequests.end()) {
            r = it->second;
            gRequests.erase(it);
        }
    }
    int request = r.request;

    size_t strings = responseLen / sizeof(char*);
    if (request == RIL_REQUEST_VOICE_REGISTRATION_STATE && response &&
        strings < kVoiceRegStrings) {
        char* padded[kVoiceRegStrings] = {};
        memcpy(padded, response, strings * sizeof(char*));
        gEnv->OnRequestComplete(t, e, padded, sizeof(padded));
        return;
    }

    std::string gsm;
    if (request == RIL_REQUEST_SIM_IO && r.simIoCommand == kCommandGetResponse && response &&
        responseLen >= sizeof(RIL_SIM_IO_Response)) {
        RIL_SIM_IO_Response io = *static_cast<RIL_SIM_IO_Response*>(response);
        if (io.simResponse && fcpToGsm(io.simResponse, &gsm)) {
            io.simResponse = &gsm[0];
            gEnv->OnRequestComplete(t, e, &io, sizeof(io));
            return;
        }
    }
    gEnv->OnRequestComplete(t, e, response, responseLen);
}

}  // namespace

extern "C" const RIL_RadioFunctions* RIL_Init(const RIL_Env* env, int argc, char** argv) {
    void* handle = dlopen(kIceraRil, RTLD_NOW);
    if (!handle) {
        ALOGE("%s: cannot load %s: %s", __func__, kIceraRil, dlerror());
        return nullptr;
    }
    auto init = reinterpret_cast<const RIL_RadioFunctions* (*)(const RIL_Env*, int, char**)>(
            dlsym(handle, "RIL_Init"));
    if (!init) {
        ALOGE("%s: %s has no RIL_Init", __func__, kIceraRil);
        dlclose(handle);
        return nullptr;
    }

    gEnv = env;
    gShimEnv = *env;
    gShimEnv.OnRequestComplete = onRequestComplete;
    gIceraFunctions = init(&gShimEnv, argc, argv);
    if (!gIceraFunctions) return nullptr;

    gShimFunctions = *gIceraFunctions;
    gShimFunctions.onRequest = onRequest;
    return &gShimFunctions;
}
