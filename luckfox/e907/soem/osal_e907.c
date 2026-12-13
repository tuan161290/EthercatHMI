/*
 * SOEM OSAL for the T153's E907 (FreeRTOS of the Lume SDK).
 *
 * Time comes from the 64-bit system counter (hal_get_count_value(), hal_get_count_freq() Hz, 24 MHz
 * on the T153), so microsecond timeouts work below the 1 ms FreeRTOS tick. esp_timer_get_time()
 * of the shared code (components/ecat) is the same clock.
 *
 * Sleeping: the core gives itself to other tasks for whole ticks (vTaskDelay), then spins to the
 * deadline. The EtherCAT cycle is as long as a tick, so its deadlines are put just after a tick
 * (e907_align_deadline(), ecat_master_port_t.align_deadline): the cycle task then wakes on the tick
 * and spins about 50 us per cycle. The tick's phase on the counter is learnt from the cycle task's
 * wake-ups (below, at the grid), so it follows a drift between the tick timer and the counter.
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

int64_t esp_timer_get_time(void)
{
   return now_us();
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

#define TICK_US    (1000000 / configTICK_RATE_HZ)
#define TICK_BIAS  50   /* grid points sit this much before the quickest wake-up after a tick */
#define TICK_GUARD 70   /* deadlines sit this much after a grid point */
#define LEARN_N    256  /* wake-ups per phase update */

/*
 * The grid: one point per tick, s_grid mod TICK_US, at or a little before the tick. vTaskDelay(k)
 * wakes on the k-th tick from now, so sleep_until_us() picks k from the grid. A grid point that
 * is early (before its tick) only makes a wake-up one tick early, which costs spinning; one that
 * is late can make it one tick late, so the grid is kept TICK_BIAS early: it comes from the
 * quickest of LEARN_N wake-ups of the cycle task (the highest priority, so the least delayed
 * one), which drops wake-ups that something else delayed and follows a slow drift of the tick.
 */
static int64_t s_grid = -1;
static TaskHandle_t s_learner;
static int64_t s_min_off = TICK_US;
static uint32_t s_nwake;

static int64_t mod_tick(int64_t t)
{
   return (t % TICK_US + TICK_US) % TICK_US;
}

static int64_t floor_grid(int64_t t)
{
   return t - mod_tick(t - s_grid);
}

/* After vTaskDelay() returned to the cycle task. */
static void learn_tick(int64_t woke)
{
   const int64_t off = mod_tick(woke - s_grid);
   if (off < s_min_off)
   {
      s_min_off = off;
   }
   if (++s_nwake >= LEARN_N)
   {
      if (s_min_off < TICK_US / 2)
      {
         s_grid = mod_tick(s_grid + s_min_off - TICK_BIAS);
      }
      s_min_off = TICK_US;
      s_nwake = 0;
   }
}

/* Called by the cycle task for every deadline (ecat_master_port_t.align_deadline): the deadline
 * nearest to t that sits TICK_GUARD after a grid point. The cycle thus follows the tick, which on
 * the Lume runs about 30 ppm off the counter (measured 2026-12-13: deadlines kept on the counter
 * drifted through the tick by 30 us a second). The first call learns the grid from 16 ticks. */
int64_t e907_align_deadline(int64_t t)
{
   if (s_grid < 0)
   {
      int64_t min_off = TICK_US;
      vTaskDelay(1);
      const int64_t ref = now_us();
      for (int i = 0; i < 16; i++)
      {
         vTaskDelay(1);
         const int64_t off = mod_tick(now_us() - ref);
         const int64_t d = off > TICK_US / 2 ? off - TICK_US : off; /* around 0 */
         if (d < min_off)
         {
            min_off = d;
         }
      }
      s_grid = mod_tick(ref + min_off - TICK_BIAS);
      s_learner = xTaskGetCurrentTaskHandle();
      if (t < now_us())
      {
         t = now_us() + TICK_US; /* learning took 17 ticks */
      }
   }
   return floor_grid(t - TICK_GUARD + TICK_US / 2) + TICK_GUARD;
}

/*
 * The cycle task aims at the grid point nearest to deadline - TICK_GUARD: its deadlines sit on the
 * grid, and one aligned to an older grid must still pick its tick after the grid moved by a few
 * microseconds (rounding down would pick the tick before and spin a whole period). Other tasks
 * take the last grid point at or before deadline - TICK_GUARD, so they never wake late.
 */
static void sleep_until_us(int64_t deadline)
{
   const int64_t now = now_us();
   if (s_grid >= 0)
   {
      const int cycle = xTaskGetCurrentTaskHandle() == s_learner;
      const int64_t aim = deadline - TICK_GUARD + (cycle ? TICK_US / 2 : 0);
      const int64_t k = (floor_grid(aim) - floor_grid(now)) / TICK_US;
      if (k >= 1)
      {
         vTaskDelay((TickType_t)k);
         if (cycle)
         {
            learn_tick(now_us());
         }
      }
   }
   else if (deadline - now > 2 * TICK_US)
   {
      vTaskDelay((TickType_t)((deadline - now - TICK_US) / TICK_US));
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
