/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * Based on code from FreedomTX (TBS) - https://github.com/tbs-fpv/freedomtx
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * SD card service for the Crossfire blob (CRSF frame type 0x3A, "OPENTX_RELATED").
 * The blob never touches the SD card: it asks the host to open/read/write/erase
 * files, as FreedomTX does in crsfRemoteRelatedHandler() (io/crsf/crossfire.cpp).
 */

#pragma once

#include <stdint.h>

// Handle one complete 0x3A frame received from crsf_tx (sync, len, type, dst, org,
// sub-command, payload, crc). Replies, when there is one, are pushed to crsf_rx.
// Runs in the menus task: it blocks on the SD card. Returns true when the blob's SD wait flag should be raised
// afterwards (always, except after a failed read or write: see _wake in crossfire_sd.cpp).
bool crossfireSdRequest(const uint8_t* frame, uint32_t total);

// The service runs in its own task (crossfire_driver.cpp), the SD hand-over in the menus task: a mutex keeps them apart.
void crossfireSdInit(void);                // create the mutex; once, before the service task starts

// The service answers requests only once the SD card has been initialised (edgeTxInit(), or the menus loop when that
// was skipped): before that a request waits in the pending slot, as the blob needs the card to finish its start-up.
void crossfireSdSetReady(void);
bool crossfireSdReady(void);

// Close the file the blob left open (flushing it) and ignore requests until crossfireSdResume(): the card is about to go
// to the USB host or the radio powers off (edgeTxClose()), while it is still mounted.
void crossfireSdCloseFile(void);
void crossfireSdResume(void);              // the card is back (edgeTxResume())

// Push one frame to crsf_rx atomically with respect to other writers (the SD service
// and the virtual serial port both write there): `first` replaces the sync byte,
// `rest` are the remaining bytes. Returns false if crsf_rx has no room.
bool crossfireRxPushFrame(uint8_t first, const uint8_t* rest, uint32_t restLen);
