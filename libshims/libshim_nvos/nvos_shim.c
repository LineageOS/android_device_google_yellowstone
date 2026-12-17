/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The KitKat libnvos builds absolute timeouts as now + ms without carrying
 * nanoseconds into seconds, so tv_nsec can reach 1.5e9. KitKat's bionic
 * accepted that; Pie's rejects it with EINVAL, which libnvos reports as
 * NvError_NotImplemented. Its pthread_cond_timedwait import is renamed to this.
 */

#include <pthread.h>
#include <time.h>

int nvos_shim_cond_timedwait(pthread_cond_t* cond, pthread_mutex_t* mutex,
                             const struct timespec* abstime) {
    struct timespec ts = *abstime;

    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += ts.tv_nsec / 1000000000L;
        ts.tv_nsec %= 1000000000L;
    }
    return pthread_cond_timedwait(cond, mutex, &ts);
}
