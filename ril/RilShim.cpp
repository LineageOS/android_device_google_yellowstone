/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "RilShim"

#include <dlfcn.h>
#include <string.h>

#include <mutex>
#include <unordered_map>

#include <log/log.h>
#include <telephony/ril.h>

/*
 * The Icera RIL (version 9) answers VOICE_REGISTRATION_STATE with the four
 * strings of the old format: state, LAC, CID and radio technology. Pie's
 * libril takes nothing but the fifteen of version 10 and later, and fails
 * every answer, so the framework never sees the modem register. Load the
 * Icera RIL from here and pad those answers to fifteen strings; the fields
 * it does not report stay null, which libril reads as their defaults.
 */

namespace {

constexpr char kIceraRil[] = "libril-icera.so";
constexpr size_t kVoiceRegStrings = 15;

const RIL_Env* gEnv;
RIL_Env gShimEnv;
RIL_RadioFunctions gShimFunctions;
const RIL_RadioFunctions* gIceraFunctions;

// The request of each token in flight.
std::mutex gRequestsLock;
std::unordered_map<RIL_Token, int> gRequests;

void onRequest(int request, void* data, size_t dataLen, RIL_Token t) {
    {
        std::lock_guard<std::mutex> lock(gRequestsLock);
        gRequests[t] = request;
    }
    gIceraFunctions->onRequest(request, data, dataLen, t);
}

void onRequestComplete(RIL_Token t, RIL_Errno e, void* response, size_t responseLen) {
    int request = -1;
    {
        std::lock_guard<std::mutex> lock(gRequestsLock);
        auto it = gRequests.find(t);
        if (it != gRequests.end()) {
            request = it->second;
            gRequests.erase(it);
        }
    }

    size_t strings = responseLen / sizeof(char*);
    if (request == RIL_REQUEST_VOICE_REGISTRATION_STATE && response &&
        strings < kVoiceRegStrings) {
        char* padded[kVoiceRegStrings] = {};
        memcpy(padded, response, strings * sizeof(char*));
        gEnv->OnRequestComplete(t, e, padded, sizeof(padded));
        return;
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
