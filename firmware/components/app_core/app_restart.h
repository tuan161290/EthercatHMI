/*
 * Why the controller started: the reset reason, and after a software error or a watchdog what the
 * panic handler recorded (app_restart.c). ESP only.
 */
#pragma once

#include <stdbool.h>

#define APP_RESTART_TEXT_LEN 256

/** Read and log the reason of this start; once, early in app_core_start(). */
void app_restart_init(void);

/** This start followed a software error, a watchdog, a brown-out or an unknown reset (alarm W002). */
bool app_restart_abnormal(void);

/** "software error (panic): Load access fault - Exception was unhandled., task seq, core 0, PC 0x4ff0a1b2" */
const char *app_restart_text(void);

/** When this start was, "2026-12-16 16:45:38" (the clock runs on across a software reset); "" without a clock */
const char *app_restart_when(void);
