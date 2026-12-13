/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * Based on code from FreedomTX (TBS) - https://github.com/tbs-fpv/freedomtx
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * USB "Agent" mode of the TBS Tango 2: a vendor HID device (VID:PID 04D8:F94C, 64-byte reports in and out) that
 * carries CRSF frames between TBS Agent (WebHID, in the PC browser) and the radio. Same class as FreedomTX
 * (targets/tbs/usbd_hid_agent.c), rewritten for EdgeTX's USB device stack.
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>

#define TANGO2_AGENT_PACKET  64

#ifdef __cplusplus
extern "C" {
#endif

#include "usbd_def.h"
extern USBD_ClassTypeDef USBD_AGENT;

// Send one 64-byte report to the PC. False when the endpoint is busy or the PC has not configured the device.
bool tango2AgentHidSend(const uint8_t* report);

// Allow the next OUT report after the ring has been emptied (see agent_usb.cpp).
void tango2AgentHidRearm(void);

#ifdef __cplusplus
}
#endif
