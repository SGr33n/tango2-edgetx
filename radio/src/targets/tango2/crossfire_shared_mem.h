/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * Based on code from FreedomTX (TBS) - https://github.com/tbs-fpv/freedomtx
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * Shared-memory interface between EdgeTX (host) and the TBS Crossfire
 * co-processor firmware blob living at CROSSFIRE_TASK_ADDRESS in upper flash.
 *
 * Layout verified against FreedomTX radio/src/io/crsf/crossfire.h (source of
 * truth) and confirmed by disassembly of TBS firmware v6.26 and v6.48.
 */

#pragma once

#include <inttypes.h>

#define SHARED_MEMORY_ADDRESS       0x10000000UL
#define CROSSFIRE_TASK_ADDRESS      0x080C0020UL

#define RTOS_API_VERSION            0x103U
#define CROSSFIRE_FIFO_SIZE         256
#define CROSSFIRE_CHANNELS_COUNT    16
#define TASK_FLAG_MAX               10
#define TRAMPOLINE_INDEX_COUNT      6

// Trampoline table indices (from FreedomTX TRAMPOLINE_INDEX enum).
// Host fills [3] and [4]; crossfire fills [0], [1], [5].
typedef enum {
  DIO_IRQ_TRAMPOLINE                = 0,
  NOTIFICATION_TIMER_IRQ_TRAMPOLINE = 1,
  DEBUG_UART_IRQ_TRAMPOLINE         = 2,
  RTOS_WAIT_FLAG_TRAMPOLINE         = 3,  // host → crossfire: CoWaitForSingleFlag
  RTOS_CLEAR_FLAG_TRAMPOLINE        = 4,  // host → crossfire: CoClearFlag
  WIFI_UART_IRQ_TRAMPOLINE          = 5,
} trampoline_index_t;

// Task flag array indices.
typedef enum {
  XF_TASK_FLAG              = 0,
  CRSF_SD_TASK_FLAG         = 1,
  BOOTLOADER_ICON_WAIT_FLAG = 2,
  TASK_FLAG_COUNT           = 3,
} task_flag_index_t;

// Bit positions inside CrossfireSharedData::crsfFlag.
typedef enum {
  CRSF_FLAG_SHOW_BOOTLOADER_ICON = 0,
  CRSF_FLAG_EEPROM_SAVE          = 1,
  CRSF_FLAG_BOOTUP               = 2,
  CRSF_FLAG_POWER_OFF            = 3,
  CRSF_FLAG_RF_OFF               = 4,
  CRSF_FLAG_XF_UPDATE_REQUIRED   = 5,
} crsf_flag_index_t;

// FIFO matching FreedomTX layout: data buffer first, then indices.
// Confirmed by disassembly: [r0, #256] = widx, [r0, #260] = ridx.
template <class T, int N>
struct CrsfFifo {
  T                data[N];   // offset 0
  volatile uint32_t widx;     // offset N
  volatile uint32_t ridx;     // offset N+4

  void clear() { widx = ridx = 0; }

  bool push(T val) volatile {
    uint32_t next = (widx + 1) & (N - 1);
    if (next == ridx) return false;
    data[widx] = val;
    widx = next;
    return true;
  }

  bool pop(T &val) volatile {
    if (widx == ridx) return false;
    val = data[ridx];
    ridx = (ridx + 1) & (N - 1);
    return true;
  }

  // Free bytes = (ridx - widx - 1) mod N, same as the blob's own FIFO code
  // (0x080C5E48 in blob 6.48).  push() keeps one slot empty.
  bool hasSpace(uint32_t n) const volatile {
    return ((ridx - widx - 1) & (N - 1)) >= n;
  }
};

// CrossfireSharedData placed at SHARED_MEMORY_ADDRESS (0x10000000, CCM base).
// Layout with natural alignment — NO __packed:
//   0:   rtosApiVersion    (4B)
//   4:   trampoline*       (4B)
//   8:   taskFlag[10]      (10B)
//  18:   [2B padding]
//  20:   crsfFlag          (4B)
//  24:   reserved1[16]     (64B)
//  88:   crsf_tx           (264B = 256+4+4)
// 352:   crsf_rx           (264B)
// 616:   reserved2[64]     (256B)
// 872:   sticks[4]         (8B)
// 880:   bitfield byte     (1B)
// 881:   [3B padding]
// 884:   channels[16]      (64B)
// 948:   end
struct CrossfireSharedData {
  uint32_t  rtosApiVersion;
  uint32_t *trampoline;
  uint8_t   taskFlag[TASK_FLAG_MAX];
  volatile uint32_t crsfFlag;
  uint32_t  reserved1[16];
  CrsfFifo<uint8_t, CROSSFIRE_FIFO_SIZE> crsf_tx;  // crossfire → host
  CrsfFifo<uint8_t, CROSSFIRE_FIFO_SIZE> crsf_rx;  // host → crossfire
  uint32_t  reserved2[64];
  int16_t   sticks[4];
  uint8_t   stick_state  : 5;
  uint8_t   gim_select   : 2;
  uint8_t   mixer_schedule : 1;
  int32_t   channels[CROSSFIRE_CHANNELS_COUNT];
};

#define crossfireSharedData \
  (*(volatile CrossfireSharedData *)(SHARED_MEMORY_ADDRESS))

#define isCrsfFlag(i)    ((crossfireSharedData.crsfFlag >> (i)) & 1u)
#define setCrsfFlag(i)   (crossfireSharedData.crsfFlag |=  (1UL << (i)))
#define clearCrsfFlag(i) (crossfireSharedData.crsfFlag &= ~(1UL << (i)))

#define isMixerScheduled()    (crossfireSharedData.mixer_schedule)
#define clearMixerScheduled() (crossfireSharedData.mixer_schedule = 0)
