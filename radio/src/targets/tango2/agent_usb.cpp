/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * Based on code from FreedomTX (TBS) - https://github.com/tbs-fpv/freedomtx
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * USB "Agent" bridge, see agent_usb.h. Modelled on FreedomTX: targets/tbs/usb_agent_driver.cpp (HID <-> CRSF),
 * io/crsf/crsf.cpp libCrsfRouting() (who gets which frame) and io/crsf/crossfire.cpp crsfThisDevice().
 *
 * Not done on purpose (a later stage of the port): the START_BOOTLOADER command and the firmware
 * update of the radio itself are only logged, nothing is flashed or restarted from here.
 */

#include "stm32_hal_ll.h"
#include "board.h"
#include "agent_usb.h"
#include "crossfire_sd.h"
#include "crossfire_shared_mem.h"
#include "tango2_log.h"
#include "timers_driver.h"
#include "crc.h"
#include "stamp.h"
#include "hal/usb_driver.h"
#include "hal/watchdog_driver.h"
#include "telemetry/crossfire.h"

#include <FreeRTOS/include/FreeRTOS.h>
#include <FreeRTOS/include/task.h>

#include <string.h>
#include <cstdio>

// C side of the USB class (usbd_hid_agent.c), declared here so that this file needs no USB library headers.
extern "C" bool tango2AgentHidSend(const uint8_t* report);
extern "C" void tango2AgentHidRearm(void);

namespace {

constexpr uint32_t PACKET = 64;
constexpr uint8_t  USB_HOST_ADDRESS = 0x10;       // LIBCRSF_USB_HOST_ADD
constexpr uint8_t  ADDR_BROADCAST = 0x00;
constexpr uint8_t  TYPE_LINK_STATS = 0x14;
constexpr uint8_t  TYPE_PING = 0x28;
constexpr uint8_t  TYPE_DEVICE_INFO = 0x29;
constexpr uint8_t  TYPE_SETTING_ENTRY = 0x2B;
constexpr uint8_t  TYPE_SETTING_READ = 0x2C;
constexpr uint8_t  TYPE_COMMAND = 0x32;
constexpr uint8_t  TYPE_FW_UPDATE = 0x38;
constexpr uint8_t  TYPE_SD = 0x3A;
constexpr uint8_t  EXT_FIRST = 0x28;              // LIBCRSF_EXT_HEADER_RANGE_START
constexpr uint8_t  EXT_LAST = 0x96;               // LIBCRSF_EXT_HEADER_RANGE_STOP (exclusive)
constexpr uint8_t  SD_SUB_LAST_WITH_PAYLOAD = 9;  // LIBCRSF_REMOTE_SD_READ_FILE_CONTENT

// Reports from the PC: filled in the USB interrupt, emptied by tango2AgentService().
constexpr uint8_t RX_SLOTS = 16;
uint8_t rxRing[RX_SLOTS][PACKET];
volatile uint8_t rxW, rxR;
volatile uint32_t rxDropped;

// Bytes for the PC: whole frames, cut into 64-byte reports (zero padded) as FreedomTX does.
constexpr uint16_t TX_SIZE = 1024;                // power of two
constexpr uint16_t TX_MASK = TX_SIZE - 1;
uint8_t txRing[TX_SIZE];
volatile uint16_t txW, txR;

// Addresses seen as origin of the PC's frames (the PC is "behind" the USB port).
uint8_t pcAddr[8];
uint8_t pcAddrCount;

// Frame parser for the PC's byte stream, and one frame waiting for room in crsf_rx.
uint8_t parseBuf[PACKET];
uint32_t parsePos;
uint8_t fwdBuf[PACKET];
uint32_t fwdLen;
uint32_t curIdx;                                  // next byte to parse in the report at rxR
uint32_t fwdSince;

uint32_t cntFromPc, cntToPc, cntBadCrc, cntNoRoom;

inline uint32_t irqSave()
{
  uint32_t pm = __get_PRIMASK();
  __disable_irq();
  return pm;
}

inline void irqRestore(uint32_t pm)
{
  if (!pm) __enable_irq();
}

bool isExtended(uint8_t type) { return type >= EXT_FIRST && type < EXT_LAST; }

// Send the next report if the endpoint is free. Task context or USB interrupt.
void pumpTx()
{
  uint32_t pm = irqSave();
  uint16_t avail = (txW - txR) & TX_MASK;
  if (avail) {
    uint8_t report[PACKET];
    uint16_t n = avail < PACKET ? avail : PACKET;
    memset(report, 0, sizeof(report));
    for (uint16_t i = 0; i < n; i++) report[i] = txRing[(txR + i) & TX_MASK];
    if (tango2AgentHidSend(report)) txR = (txR + n) & TX_MASK;
  }
  irqRestore(pm);
}

// Log a frame: the first few of each type, then one in 64 (the update of a receiver is thousands of frames).
void trace(const char* dir, const uint8_t* f, uint32_t total)
{
#if defined(TANGO2_LOG)
  static uint16_t seen[256];
  static uint16_t lines;
  uint8_t type = f[2];
  if (lines >= 400) return;
  uint16_t k = seen[type]++;
  if (k >= 8 && (k % 64) != 0) return;
  lines++;
  char hex[3 * 16 + 1];
  uint32_t n = total < 16 ? total : 16;
  for (uint32_t i = 0; i < n; i++) snprintf(hex + 3 * i, 4, "%02x ", f[i]);
  hex[3 * n] = 0;
  T2LOG("agent %s type 0x%02x #%u n=%lu: %s", dir, type, (unsigned)(k + 1), (unsigned long)total, hex);
#else
  (void)dir; (void)f; (void)total;
#endif
}

void learnAddress(uint8_t org)
{
  if (org == ADDR_BROADCAST || org == RADIO_ADDRESS || org == MODULE_ADDRESS || org == UART_SYNC) return;
  for (uint8_t i = 0; i < pcAddrCount; i++)
    if (pcAddr[i] == org) return;
  if (pcAddrCount < sizeof(pcAddr)) {
    pcAddr[pcAddrCount++] = org;
    T2LOG("agent: PC address 0x%02x", org);
  }
}

void put32(uint8_t*& p, uint32_t v)
{
  *p++ = v >> 24; *p++ = v >> 16; *p++ = v >> 8; *p++ = v;
}

void finishAndSend(uint8_t* buf, uint32_t bodyEnd)
{
  buf[1] = bodyEnd - 1;                              // length: type .. crc
  buf[bodyEnd] = crc8(&buf[2], buf[1] - 1);
  uint32_t total = bodyEnd + 1;
  trace("tx", buf, total);
  if (!tango2AgentSendFrame(buf, total)) cntNoRoom++;
}

// Answer to a ping: name, serial number, hardware id and firmware id (libCrsfPackDeviceInfo). Hardware id and
// serial number are the ones the TBS bootloader keeps in its own flash.
void sendDeviceInfo(uint8_t dst)
{
  const uint32_t hwId = *(const volatile uint32_t*)0x08007F00;
  const uint32_t serial = *(const volatile uint32_t*)0x08007F08;
  // encoded like FreedomTX: major << 8 | minor * 10, plus revision (3.0.0 -> 0x300, far above any FreedomTX
  // release, so TBS Agent never offers to "update" EdgeTX with FreedomTX)
  const uint32_t fwId = ((VERSION_MAJOR << 8) | (VERSION_MINOR * 10)) + VERSION_REVISION;

  uint8_t buf[PACKET];
  uint8_t* p = buf;
  *p++ = UART_SYNC;
  *p++ = 0;
  *p++ = TYPE_DEVICE_INFO;
  *p++ = dst;
  *p++ = RADIO_ADDRESS;
  static const char name[] = "Tango II";
  memcpy(p, name, sizeof(name));                     // with the terminating zero
  p += sizeof(name);
  put32(p, serial);
  put32(p, hwId);
  put32(p, fwId);
  *p++ = 0;                                          // no parameters
  *p++ = 1;                                          // parameter protocol version
  finishAndSend(buf, p - buf);
}

void sendSettingEntry()
{
  uint8_t buf[PACKET];
  uint8_t* p = buf;
  *p++ = UART_SYNC;
  *p++ = 0;
  *p++ = TYPE_SETTING_ENTRY;
  *p++ = USB_HOST_ADDRESS;
  *p++ = RADIO_ADDRESS;
  *p++ = 0;                                          // parameter number
  finishAndSend(buf, p - buf);
}

// Frames addressed to the radio itself (libcrsf crsfThisDevice()).
void handleForRadio(const uint8_t* f, uint32_t total)
{
  uint8_t type = f[2];
  uint8_t org = f[4];
  switch (type) {
    case TYPE_PING:
      sendDeviceInfo(org);
      break;
    case TYPE_SETTING_READ:
      sendSettingEntry();
      break;
    case TYPE_SD:
      crossfireSdRequest(f, total);                  // replies find their way back through tango2AgentSendFrame()
      break;
    case TYPE_COMMAND:
    case TYPE_FW_UPDATE:
      // START_BOOTLOADER and the update of the radio's own firmware: stage C, not handled yet
      T2LOG("agent: type 0x%02x for the radio NOT handled (stage C)", type);
      break;
    default:
      T2LOG("agent: type 0x%02x for the radio ignored", type);
      break;
  }
}

bool mustNotDrop(uint8_t type, const uint8_t* f)
{
  return type == TYPE_FW_UPDATE || (type == TYPE_SD && f[5] <= SD_SUB_LAST_WITH_PAYLOAD);
}

void handlePcFrame(const uint8_t* f, uint32_t total)
{
  cntFromPc++;
  trace("rx", f, total);
  uint8_t type = f[2];
  bool ext = isExtended(type) && total >= 5;
  uint8_t dst = ext ? f[3] : ADDR_BROADCAST;
  if (ext) learnAddress(f[4]);

  bool toRadio = ext && (dst == RADIO_ADDRESS || (type == TYPE_PING && dst == ADDR_BROADCAST));
  bool toBlob = !(ext && dst == RADIO_ADDRESS);

  if (toRadio) handleForRadio(f, total);
  if (toBlob) {
    memcpy(fwdBuf, f, total);
    fwdLen = total;
    fwdSince = get_tmr10ms();
  }
}

// Push the waiting frame to the blob. False: still waiting.
bool forwardToBlob()
{
  if (!fwdLen) return true;
  if (crossfireRxPushFrame(UART_SYNC, fwdBuf + 1, fwdLen - 1)) {
    fwdLen = 0;
    return true;
  }
  if ((uint32_t)(get_tmr10ms() - fwdSince) > 200) {   // the blob took nothing for 2 s
    T2LOG("agent: frame type 0x%02x for the blob dropped, crsf_rx full", fwdBuf[2]);
    fwdLen = 0;
    return true;
  }
  return false;
}

void feedByte(uint8_t b)
{
  if (parsePos == 0 && b != UART_SYNC && b != RADIO_ADDRESS && b != MODULE_ADDRESS) return;   // padding
  parseBuf[parsePos++] = b;
  if (parsePos < 2) return;
  uint32_t total = (uint32_t)parseBuf[1] + 2;
  if (total < 4 || total > PACKET) {
    parsePos = 0;
    return;
  }
  if (parsePos < total) return;
  parsePos = 0;
  if (parseBuf[total - 1] != crc8(&parseBuf[2], total - 3)) {
    cntBadCrc++;
    T2LOG("agent: bad CRC from the PC (type 0x%02x, %lu bytes)", parseBuf[2], (unsigned long)total);
    return;
  }
  handlePcFrame(parseBuf, total);
}

}  // namespace

// ---- called by the USB class -------------------------------------------------------------------------------

extern "C" bool tango2AgentUsbRx(const uint8_t* report, uint32_t len)
{
  uint8_t next = (rxW + 1) % RX_SLOTS;
  if (next == rxR) {
    rxDropped++;
    return false;
  }
  if (len > PACKET) len = PACKET;
  memcpy(rxRing[rxW], report, len);
  if (len < PACKET) memset(&rxRing[rxW][len], 0, PACKET - len);
  rxW = next;
  return ((rxW + 1) % RX_SLOTS) != rxR;             // room for one more report
}

extern "C" void tango2AgentUsbTxDone(void)
{
  pumpTx();
}

extern "C" void tango2AgentUsbReset(void)
{
  rxW = rxR = 0;
  txW = txR = 0;
  pcAddrCount = 0;
  parsePos = 0;
  fwdLen = 0;
  curIdx = 0;
}

// ---- API -----------------------------------------------------------------------------------------------------

bool tango2AgentActive(void)
{
  return getSelectedUsbMode() == USB_AGENT_MODE && usbStarted();
}

bool tango2AgentOwnsAddress(uint8_t address)
{
  if (!tango2AgentActive()) return false;
  if (address == USB_HOST_ADDRESS) return true;
  for (uint8_t i = 0; i < pcAddrCount; i++)
    if (pcAddr[i] == address) return true;
  return false;
}

bool tango2AgentSendFrame(const uint8_t* frame, uint32_t total)
{
  if (total < 4 || total > PACKET) return false;
  uint32_t pm = irqSave();
  uint16_t room = (txR - txW - 1) & TX_MASK;
  bool ok = room >= total;
  if (ok) {
    txRing[txW & TX_MASK] = UART_SYNC;
    for (uint32_t i = 1; i < total; i++) txRing[(txW + i) & TX_MASK] = frame[i];
    txW = (txW + total) & TX_MASK;
    cntToPc++;
  }
  irqRestore(pm);
  if (ok) pumpTx();
  return ok;
}

int tango2AgentFromBlob(const uint8_t* f, uint32_t total)
{
  if (!tango2AgentActive()) return 1;
  uint8_t type = f[2];

  if (isExtended(type) && total >= 5 && tango2AgentOwnsAddress(f[3])) {
    trace("blob->pc", f, total);
    if (tango2AgentSendFrame(f, total)) return 0;
    if (!mustNotDrop(type, f)) {
      cntNoRoom++;
      return 0;
    }
    static uint32_t retrySince;
    uint32_t now = get_tmr10ms();
    if (!retrySince) retrySince = now ? now : 1;
    if ((uint32_t)(now - retrySince) > 200) {        // the PC takes nothing for 2 s: drop, do not stall the blob
      retrySince = 0;
      cntNoRoom++;
      T2LOG("agent: frame type 0x%02x for the PC dropped, queue full for 2 s", type);
      return 0;
    }
    return -1;
  }

  // Not for the PC: EdgeTX gets it. A copy goes to the PC when there is room (not link statistics, not the
  // blob's requests to the radio's SD).
  if (type != TYPE_LINK_STATS && type != TYPE_SD) tango2AgentSendFrame(f, total);
  return 1;
}

void tango2AgentLogState(void)
{
#if defined(TANGO2_LOG)
  static bool wasActive;
  bool active = tango2AgentActive();
  if (active == wasActive) return;
  wasActive = active;
  if (active) {
    T2LOG("agent: enter, crsfFlag 0x%02lx stick_state %u stk0 %d", (unsigned long)(crossfireSharedData.crsfFlag & 0xFF),
          (unsigned)crossfireSharedData.stick_state, (int)crossfireSharedData.sticks[0]);
  } else {
    T2LOG("agent: exit, frames from PC %lu to PC %lu, no room %lu, rx dropped %lu, crsfFlag 0x%02lx stick_state %u stk0 %d",
          (unsigned long)cntFromPc, (unsigned long)cntToPc, (unsigned long)cntNoRoom, (unsigned long)rxDropped,
          (unsigned long)(crossfireSharedData.crsfFlag & 0xFF), (unsigned)crossfireSharedData.stick_state,
          (int)crossfireSharedData.sticks[0]);
  }
#endif
}

void tango2AgentService(void)
{
  if (!tango2AgentActive()) return;

  tango2AgentHidRearm();
  while (rxR != rxW) {
    if (!forwardToBlob()) break;                       // the blob has not taken the previous frame yet
    const uint8_t* rep = rxRing[rxR];
    while (curIdx < PACKET) {
      feedByte(rep[curIdx++]);
      if (fwdLen && !forwardToBlob()) goto stalled;    // keep the position, continue on the next call
    }
    WDG_RESET();
    curIdx = 0;
    rxR = (rxR + 1) % RX_SLOTS;
    tango2AgentHidRearm();
  }
stalled:
  pumpTx();
}
