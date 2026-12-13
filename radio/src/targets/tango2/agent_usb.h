/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * Based on code from FreedomTX (TBS) - https://github.com/tbs-fpv/freedomtx
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * USB "Agent" mode of the TBS Tango 2: bridge between the PC (TBS Agent, WebHID) and the radio's CRSF world.
 * It plays the part of FreedomTX's libCrsfRouting() with three ports:
 *   - the PC (USB HID, usbd_hid_agent.c),
 *   - the Crossfire blob (crsf_rx / crsf_tx, crossfire_driver.cpp),
 *   - the radio itself (ping / device info, SD file service, crossfire_sd.cpp).
 * Frames from the PC go to the radio when addressed to it (RADIO_ADDRESS, or a broadcast ping) and to the blob
 * otherwise. Frames from the blob go to the PC when addressed to an address the PC has used as origin; the
 * others reach EdgeTX as usual (and, except link statistics, a copy goes to the PC).
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif
// Called by the USB class (usbd_hid_agent.c), in the USB interrupt.
bool tango2AgentUsbRx(const uint8_t* report, uint32_t len);   // false: ring full, the endpoint stays NAKed
void tango2AgentUsbTxDone(void);
void tango2AgentUsbReset(void);
#ifdef __cplusplus
}
#endif

bool tango2AgentActive(void);                       // Agent mode selected and the USB device running
bool tango2AgentOwnsAddress(uint8_t address);       // a device behind the USB cable

// Queue a complete CRSF frame for the PC. False: no room (the caller decides whether to retry).
bool tango2AgentSendFrame(const uint8_t* frame, uint32_t total);

// Frame read from crsf_tx by the blob demultiplexer. Returns 1 when EdgeTX should still receive it, 0 when it was
// consumed (sent to the PC or dropped), -1 when it must be offered again later (the PC queue is full).
int tango2AgentFromBlob(const uint8_t* frame, uint32_t total);

// Log line when the mode starts and when it ends (USB cable unplugged). Task context, any period. Log builds only.
void tango2AgentLogState(void);

// Task context, every few milliseconds while the mode is active: parse what the PC sent and route it.
void tango2AgentService(void);
