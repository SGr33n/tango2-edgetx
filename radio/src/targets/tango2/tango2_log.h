/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * Event log for the Tango 2 port. Lines are formatted into a RAM ring (any task, never from
 * an interrupt) and appended to /LOGS/Tango2.log on the SD card by the menus task (the previous session's file is renamed Tango2_YYYYMMDD_HHMMSS.log, last 40 kept). Build with
 * -DTANGO2_LOG=ON; without it every call compiles to nothing.
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>

#if defined(TANGO2_LOG) && !defined(BOOT) && !defined(SIMU)

void tango2LogPrintf(const char* fmt, ...) __attribute__((format(__printf__, 1, 2)));

// Append the pending lines to /LOGS/Tango2.log. `force` ignores the 2 s pacing (shutdown, USB storage).
// Does nothing while the SD card is not mounted or belongs to the USB host. Menus task only.
void tango2LogFlush(bool force);

// Current RTC date and time, prefixed by `tag`.
void tango2LogTime(const char* tag);

// Size and last-modified time FatFs reports for `path` (touches the SD card: menus task only).
void tango2LogFile(const char* path);

// Cycle counter of the core (DWT, 168 MHz) for timings below the 1 ms tick: take differences only, it wraps after ~25 s.
// Any task. tango2CyclesInit() once at start-up.
#define T2_CYCLES_PER_US 168u
void tango2CyclesInit(void);
uint32_t tango2Cycles(void);

#define T2LOG(...) tango2LogPrintf(__VA_ARGS__)
#define T2LOG_TIME(tag) tango2LogTime(tag)
#define T2LOG_FILE(path) tango2LogFile(path)

#else

#define T2_CYCLES_PER_US 168u
static inline void tango2CyclesInit(void) {}
static inline uint32_t tango2Cycles(void) { return 0; }

#define T2LOG(...) do { } while (0)
#define T2LOG_TIME(tag) do { } while (0)
#define T2LOG_FILE(path) do { } while (0)
static inline void tango2LogFlush(bool) {}

#endif
