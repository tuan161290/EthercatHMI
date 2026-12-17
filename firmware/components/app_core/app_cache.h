/*
 * ESP32-P4 cache arbiter livelock workaround (app_cache.c, esp-idf#19369). The fix itself is a
 * constructor; app_cache_check() logs the state and keeps the object file linked.
 */
#pragma once

/** Log the cache arbitration fields; once, at start-up. */
void app_cache_check(void);
