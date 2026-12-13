/*
 * SOEM OSAL definitions for the T153's E907 (FreeRTOS of the Lume SDK, one core).
 *
 * This software is dual-licensed under GPLv3 and a commercial
 * license. See the file SOEM/LICENSE.md distributed with this software for
 * full license information.
 */

#ifndef _osal_defs_
#define _osal_defs_

#ifdef __cplusplus
extern "C" {
#endif

#include <time.h>
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#ifdef EC_DEBUG
#include <stdio.h>
#define EC_PRINT printf
#else
#define EC_PRINT(...) \
   do                 \
   {                  \
   } while (0)
#endif

#ifndef OSAL_PACKED
#define OSAL_PACKED_BEGIN
#define OSAL_PACKED __attribute__((__packed__))
#define OSAL_PACKED_END
#endif

#define ec_timet            struct timespec

/* The SDK's hal_v2 OSAL has its own osal_timer_start() (drivers/hal_v2/include/osal/hal_timer.h,
 * another signature): SOEM's is renamed here, before osal.h declares it. Code that includes both
 * SOEM and SDK OSAL headers cannot be one file (hence src/ehmi_soem.c). */
#define osal_timer_start    soem_osal_timer_start

#define OSAL_THREAD_HANDLE  TaskHandle_t
#define OSAL_THREAD_FUNC    void
#define OSAL_THREAD_FUNC_RT void

/* SOEM stores mutexes as `osal_mutext *`, which makes this a SemaphoreHandle_t. */
#define osal_mutext         struct QueueDefinition

#ifdef __cplusplus
}
#endif

#endif
