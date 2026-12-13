/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * Driver for the TBS Crossfire co-processor firmware blob on the Tango 2.
 * The blob lives at CROSSFIRE_TASK_ADDRESS (0x080C0020) in upper flash and
 * communicates with EdgeTX via shared CCM RAM at SHARED_MEMORY_ADDRESS
 * (0x10000000).
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Set up shared memory, trampoline, and launch the crossfire FreeRTOS task.
// Must be called after the FreeRTOS scheduler has started (from tasksStart or
// menusTask init path), NOT from boardInit().
void crossfireTaskStart(void);
void crossfireInjectSticks(void);   // blob sticks -> ADC pipeline (see crossfire_driver.cpp)

// Signal the crossfire task that new channel data is ready.
// Call from the mixer task after channelOutputs[] have been computed.
void crossfireSetXfFlag(void);

// Copy channelOutputs[] into shared memory channels[].
// Call periodically from the mixer task.
void crossfireUpdateChannels(void);

// Process one iteration of the host-side crossfire service loop:
//   - drains crsf_tx FIFO (telemetry from crossfire → EdgeTX)
//   - triggers mixer when mixer_schedule is set by the crossfire task
// Call from a periodic task or the menus task perMain loop.
void crossfireServiceLoop(void);

// Hall stick calibration protocol with the blob (found by reading the blob):
// stick_state 1..9 = hold the stick at point P0..P8, 10 = compute, >10 = normal stick output,
// 14 = store (the blob frees its buffers), 15 = idle. gim_select: 0 left, 1 both, 2 right.
uint8_t crossfireGetStickState(void);
void crossfireSetStickState(uint8_t state);
void crossfireSetGimSelect(uint8_t gimbal);

// Turn the internal RF off / on (CRSF_FLAG_RF_OFF): used while the SD card is exported over USB.
void crossfireSetRfOff(bool off);

// Answer the SD requests (CRSF 0x3A) the blob has queued in crsf_tx: files under /CROSSFIRE/ on
// the SD card, see crossfire_sd.cpp. Menus task only (it blocks on the card).
void crossfireSdService(void);

// Log (and reset) the round-trip timings of the SD requests collected by crossfireSdService(). Log builds only.
void crossfireSdStatsLog(void);

// Ask the blob to save its configuration to /CROSSFIRE/EEPROM.bin (needs the SD card mounted: call it
// before edgeTxClose()). Safe to call more than once: it only runs the first time.
void crossfireSaveConfig(void);

// Stop the blob task (shutdown only).
void crossfireSuspend(void);

// Read-only state for the diagnostic screen (USB storage mode)
uint8_t crossfireGetFlags(void);       // shared crsfFlag
uint8_t crossfireGetPc1(void);         // GPIOC output bit 1: the blob's RF part sets it when started
int16_t crossfireGetStick(uint8_t i);  // sticks[i] as written by the blob

// Return true if the crossfire firmware blob is present in flash.
bool crossfireIsPresent(void);

// Startup checks only (checkThrottleStick()): wait until the blob has written its first stick data (stick_state
// set), at most `timeout10ms` ticks. The blob needs ~1.5 s after power-on to start; the service task answers its SD
// requests meanwhile. Without the wait a quick reboot would run the throttle check with the sticks still at zero.
void crossfireWaitReady(uint32_t timeout10ms);

// Signal the crossfire blob to stop RF and wind down before power is cut.
// Sets CRSF_FLAG_POWER_OFF in shared memory.  Call from boardOff() before pwrOff().
void crossfireShutdown(void);

#ifdef __cplusplus
}

#include "hal/serial_driver.h"

// Virtual serial driver for the internal module port.  Bytes EdgeTX would
// write to a module UART go to the blob's crsf_rx FIFO (RC channel frames are
// dropped: channels travel through shared memory); bytes the blob writes to
// crsf_tx are returned as the module's RX data.
extern const etx_serial_driver_t CrossfireSharedSerialDriver;
#endif
