// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Set up the speaker and vibration motor (per menuconfig) and the playback
 * task. A missing speaker or motor is logged and skipped, never fatal. */
esp_err_t app_sound_init(void);

/* Queue the "TouchDown!!" shout and buzz. Non-blocking, any task; at most two
 * celebrations wait while one plays, further requests are dropped. */
void app_sound_touchdown(void);

#ifdef __cplusplus
}
#endif
