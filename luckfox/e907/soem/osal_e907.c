/*
 * SOEM OSAL for the T153's E907 (FreeRTOS of the Lume SDK).
 *
 * Time comes from the 64-bit system counter (hal_get_count_value(), hal_get_count_freq() Hz, 24 MHz
 * on the T153), so microsecond timeouts work below the 1 ms FreeRTOS tick. The E907 runs the
 * EtherCAT loop alone, so sleeps shorter than two ticks spin; longer ones give the core to other
 * tasks for whole ticks first.
 *
 * This software is dual-licensed under GPLv3 and a commercial
 * license. See the file SOEM/LICENSE.md distributed with this software for
 * full license information.
 */

#include <stdlib.h>
#include <string.h>
#include "osal.h"
#include <hal_time.h>

#define SOEM_TASK_PRIO (configMAX_PRIORITIES - 3) /* below the EtherCAT task (ehmi_e907.c) */

static uint32_t s_freq;

/* Counter -> microseconds without overflowing for the counter's whole range. */
static int64_t now_us(void)
{
   if (s_freq == 0)
   {
      s_freq = hal_get_count_freq();
   }
   const uint64_t c = hal_get_count_value();
   return (int64_t)((c / s_freq) * 1000000u + (c % s_freq) * 1000000u / s_freq);
}

static inline int64_t timespec_to_us(const ec_timet *ts)
{
   return (int64_t)ts->tv_sec * 1000000 + ts->tv_nsec / 1000;
}

static inline void us_to_timespec(int64_t usec, ec_timet *ts)
{
   ts->tv_sec = usec / 1000000;
   ts->tv_nsec = (usec % 1000000) * 1000;
}

void osal_get_monotonic_time(ec_timet *ts)
{
   us_to_timespec(now_us(), ts);
}

/* No wall clock on this core: the counter since power-on (SOEM uses it for error timestamps). */
ec_timet osal_current_time(void)
{
   ec_timet ts;
   us_to_timespec(now_us(), &ts);
   return ts;
}

void osal_time_diff(ec_timet *start, ec_timet *end, ec_timet *diff)
{
   osal_timespecsub(end, start, diff);
}

void osal_timer_start(osal_timert *self, uint32 timeout_usec)
{
   us_to_timespec(now_us() + timeout_usec, &self->stop_time);
}

boolean osal_timer_is_expired(osal_timert *self)
{
   return now_us() >= timespec_to_us(&self->stop_time);
}

static void sleep_until_us(int64_t deadline)
{
   const int64_t tick_us = 1000000 / configTICK_RATE_HZ;
   int64_t remaining = deadline - now_us();

   if (remaining > 2 * tick_us)
   {
      vTaskDelay((TickType_t)((remaining - tick_us) / tick_us));
   }
   while (now_us() < deadline)
   {
   }
}

int osal_usleep(uint32 usec)
{
   sleep_until_us(now_us() + usec);
   return 0;
}

int osal_monotonic_sleep(ec_timet *ts)
{
   sleep_until_us(timespec_to_us(ts));
   return 0;
}

void *osal_malloc(size_t size)
{
   return malloc(size);
}

void osal_free(void *ptr)
{
   free(ptr);
}

typedef struct
{
   void (*func)(void *);
   void *param;
} osal_thread_start_t;

/* FreeRTOS tasks must not return; SOEM thread functions may. */
static void osal_thread_trampoline(void *arg)
{
   osal_thread_start_t start = *(osal_thread_start_t *)arg;
   free(arg);
   start.func(start.param);
   vTaskDelete(NULL);
}

static int osal_thread_spawn(void *thandle, const char *name, int stacksize, void *func, void *param,
                             UBaseType_t prio)
{
   osal_thread_start_t *start = malloc(sizeof(*start));
   if (!start)
   {
      return 0;
   }
   start->func = (void (*)(void *))func;
   start->param = param;
   if (xTaskCreate(osal_thread_trampoline, name, stacksize / sizeof(StackType_t), start, prio,
                   (TaskHandle_t *)thandle) != pdPASS)
   {
      free(start);
      return 0;
   }
   return 1;
}

int osal_thread_create(void *thandle, int stacksize, void *func, void *param)
{
   return osal_thread_spawn(thandle, "soem_wk", stacksize, func, param, tskIDLE_PRIORITY + 2);
}

int osal_thread_create_rt(void *thandle, int stacksize, void *func, void *param)
{
   return osal_thread_spawn(thandle, "soem_rt", stacksize, func, param, SOEM_TASK_PRIO);
}

void *osal_mutex_create(void)
{
   return xSemaphoreCreateMutex();
}

void osal_mutex_destroy(void *mutex)
{
   if (mutex)
   {
      vSemaphoreDelete((SemaphoreHandle_t)mutex);
   }
}

void osal_mutex_lock(void *mutex)
{
   xSemaphoreTake((SemaphoreHandle_t)mutex, portMAX_DELAY);
}

void osal_mutex_unlock(void *mutex)
{
   xSemaphoreGive((SemaphoreHandle_t)mutex);
}
