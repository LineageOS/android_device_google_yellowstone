/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * SSLv3_client_method(), which BoringSSL dropped, for
 * glgps_nvidiaTegra2android. TLS_client_method() negotiates the highest
 * version both sides support.
 */

#include <openssl/ssl.h>

extern "C" const SSL_METHOD* SSLv3_client_method(void) {
    return TLS_client_method();
}
