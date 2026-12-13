/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * Based on code from FreedomTX (TBS) - https://github.com/tbs-fpv/freedomtx
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * TBS Crossfire co-processor driver for the Tango 2.
 *
 * The crossfire firmware blob at 0x080C0020 (upper flash, 256KB region) is a
 * standalone application compiled for the same STM32F407.  It communicates
 * with EdgeTX via a CrossfireSharedData struct pinned at 0x10000000 (CCM RAM
 * base) and a trampoline table whose address is stored in that struct.
 *
 * Interface (verified from FreedomTX source + binary disassembly v6.26/v6.48):
 *   shared.rtosApiVersion         must be 0x103 before task entry
 *   shared.trampoline[3]          host provides CoWaitForSingleFlag wrapper
 *   shared.trampoline[4]          host provides CoClearFlag wrapper
 *   shared.taskFlag[i] = i        synthetic flag handle → event group bit i
 *   shared.trampoline[0,1,5]      written back by crossfire during its init
 *   shared.mixer_schedule         set by crossfire to request a mixer run
 *   shared.channels[]             written by host, read by crossfire for TX
 *   shared.sticks[]               written by crossfire (Hall sensor values)
 *   shared.crsf_tx                crossfire → host (telemetry CRSF frames)
 *   shared.crsf_rx                host → crossfire (config frames)
 *
 * Crossfire SRAM layout (fixed, compiled into blob):
 *   (blob 6.48; values differ per blob version)
 *   .data  0x20015000-0x2001812C  (~12.3 KB)
 *   .bss   0x20018130-0x2001C6BC  (~17.9 KB)
 *   stack  grows down from 0x20020000
 * EdgeTX heap must not exceed 0x20015000 — enforced in the linker script.
 */

#include "stm32_hal_ll.h"
#include "board.h"
#include "crossfire_shared_mem.h"
#include "crossfire_driver.h"
#include "crossfire_sd.h"
#include "agent_usb.h"
#include "tango2_log.h"
#include "mixer_scheduler.h"
#include "globals.h"
#include "os/task.h"
#include "tasks.h"
#include "tasks/mixer_task.h"
#include "os/sleep.h"
#include "hal/adc_driver.h"
#include "hal/usb_driver.h"
#include "sdcard.h"
#include "telemetry/crossfire.h"
#if defined(LUA)
#include "lua/lua_states.h"
#endif
#include "edgetx.h"
#include "telemetry/telemetry.h"
#include "debug.h"
#include "hal/watchdog_driver.h"

#include <FreeRTOS/include/FreeRTOS.h>
#include <FreeRTOS/include/task.h>
#include <FreeRTOS/include/event_groups.h>

#include <string.h>
#include <cstdio>

// ---------------------------------------------------------------------------
// Crossfire task wrapper stack.
// FreeRTOS only uses this for the initial context frame (~18 words).  After
// launch the crossfire firmware overrides SP to 0x20020000 (top of its own
// SRAM region).  Stack overflow detection is disabled in FreeRTOSConfig.h so
// the SP mismatch does not trigger an assertion.
// ---------------------------------------------------------------------------
#define CROSSFIRE_STACK_SIZE   64   // words (256 bytes) — enough for the initial frame, as FreedomTX

static task_handle_t _xf_task_id;
static StackType_t   _xf_stack[CROSSFIRE_STACK_SIZE] __CCMRAM;

// The blob's service task, as FreedomTX's systemTask: the frame pump, the SD requests and the USB Agent bridge run here
// and not in the menus task, so the blob is served also while the menus task is blocked (startup alerts, loading a model,
// the SD manager). Same priority as the menus task, as FreedomTX (both 10 there): the loop never sleeps, it only yields,
// so a request of the blob is seen at once (it waits for each reply) and the menus task still runs. FatFs is re-entrant
// (FF_FS_REENTRANT).
// FreedomTX gives its systemTask 504 words in the CCM; here a little more (FatFs long-name buffers of 512 bytes
// are on the stack, FF_USE_LFN 2) and the largest that fits: see the "stack" line of the log to check it.
#define SYSTEM_STACK_SIZE      576   // words (2304 bytes)
#define SYSTEM_TASK_PRIO       MENUS_TASK_PRIO
static task_handle_t _sys_task_id;
static StackType_t   _sys_stack[SYSTEM_STACK_SIZE] __CCMRAM __ALIGNED(8);
static void crossfire_system_task();

// ---------------------------------------------------------------------------
// FreeRTOS event group — replaces CoOS flags for blob-internal signals.
// Bit i corresponds to taskFlag[i] = i, for i in 1..TASK_FLAG_MAX-1.
// Flag 0 (XF_TASK_FLAG, ISR wakeup) uses a task notification instead so
// that vTaskNotifyGiveFromISR reaches the crossfire task directly, without
// the timer-daemon hop that xEventGroupSetBitsFromISR requires.
// ---------------------------------------------------------------------------
static StaticEventGroup_t _event_group_buf __CCMRAM;
static EventGroupHandle_t _event_group;

// ---------------------------------------------------------------------------
// Trampoline table.  Entries [3] and [4] are provided by the host (here).
// Entries [0], [1], [5] are written back by the crossfire firmware during its
// own initialisation (DIO IRQ, notification timer, WiFi UART callbacks).
// ---------------------------------------------------------------------------
static uint32_t _trampoline[TRAMPOLINE_INDEX_COUNT] __CCMRAM;

// ---------------------------------------------------------------------------
// CoOS-compatible wrappers (called by the crossfire blob via trampoline).
//
// CoWaitForSingleFlag(OS_FlagID id, U32 timeTick, StatusType *perr)
//   r0 = flag_id  (= taskFlag[i] = i)
//   r1 = ticks    (always 1 in observed call sites)
//   r2 = perr     (caller leaves garbage, never read by callee — ignored)
// CoClearFlag(OS_FlagID id)
//   r0 = flag_id
// ---------------------------------------------------------------------------
static uint32_t __attribute__((used))
crsf_wait_flag(uint8_t flag_id, uint32_t ticks)
{
  // CoOS: timeout==0 means wait forever; FreeRTOS: 0 ticks returns immediately.
  if (ticks == 0) ticks = portMAX_DELAY;

  if (flag_id == 0) {
    // XF_TASK_FLAG: direct task notification — bypasses the timer daemon that
    // xEventGroupWaitBits/SetBitsFromISR route through (~1 ms saved per wakeup).
    // ulTaskNotifyTake clears the notification on exit (pdTRUE).
    return ulTaskNotifyTake(pdTRUE, ticks) ? 0u : 5u;
  }

  EventBits_t bit = (1u << flag_id);
  EventBits_t got = xEventGroupWaitBits(_event_group,
                                        bit,
                                        pdFALSE,   // do not clear on exit (CoOS manual-reset)
                                        pdTRUE,    // wait for all (single bit)
                                        ticks);
  return (got & bit) ? 0u : 5u;  // 0=E_OK, 5=E_TIMEOUT (CoOS values)
}

static uint32_t __attribute__((used))
crsf_clear_flag(uint8_t flag_id)
{
  if (flag_id == 0) {
    // ulTaskNotifyTake(pdTRUE) already cleared the value on exit; this handles
    // the timeout case where the blob clears without having consumed the signal.
    ulTaskNotifyValueClear(_xf_task_id._rtos_handle, UINT32_MAX);
    return 0u;
  }
  xEventGroupClearBits(_event_group, (1u << flag_id));
  return 0u;
}

// ---------------------------------------------------------------------------
// ISR-safe XF_TASK_FLAG setter via task notification (no timer daemon hop).
// ---------------------------------------------------------------------------
static inline void crossfire_set_xf_flag_from_isr(void)
{
  if (!_xf_task_id._rtos_handle) return;
  BaseType_t woken = pdFALSE;
  vTaskNotifyGiveFromISR(_xf_task_id._rtos_handle, &woken);
  portYIELD_FROM_ISR(woken);
}

// ---------------------------------------------------------------------------
// EXTI15_10_IRQHandler — SX12xx DIO interrupts.
//
// The blob wires four rising-edge inputs, PE.10..PE.13 (EXTI10..13, found by
// disassembling its pin table), and enables them in IMR/EXTICR itself.  Its
// trampoline[DIO_IRQ_TRAMPOLINE] handler clears the pending bits of those four
// lines; the actual work happens in the blob task, which we wake here.
// This mirrors FreedomTX INTERRUPT_EXTI_IRQHandler.  We own the vector rather
// than going through stm32_exti_driver, which dispatches per line and would
// drop edges on every line but the one registered.
// ---------------------------------------------------------------------------
extern "C" void EXTI15_10_IRQHandler(void)
{
  if (_trampoline[DIO_IRQ_TRAMPOLINE]) {
    ((void (*)(void))_trampoline[DIO_IRQ_TRAMPOLINE])();
    crossfire_set_xf_flag_from_isr();
  } else {
    // Nobody has claimed these lines yet: clear them so a stray edge cannot
    // re-enter the ISR forever.
    EXTI->PR = 0xFC00u;
  }
}

// ---------------------------------------------------------------------------
// DMA1_Stream2_IRQHandler — ESP (WiFi) UART4 RX transfer complete.
//
// After a start-up delay the blob unconditionally powers the ESP (PA.3), sets
// up UART4 RX into a 512-byte buffer with DMA1 Stream 2 (normal mode, TCIE) and
// enables this IRQ at NVIC priority 0.  Without a handler the vector falls
// through to Default_Handler (endless loop) as soon as 512 bytes have arrived.
// Mirrors FreedomTX ESP_DMA_Stream_IRQHandler.  The blob routine re-arms the
// stream and uses no OS calls, which is why priority 0 (above the FreeRTOS
// syscall ceiling) is acceptable here: do NOT call any FreeRTOS API from this ISR.
// ---------------------------------------------------------------------------
extern "C" void DMA1_Stream2_IRQHandler(void)
{
  if (DMA1->LISR & DMA_LISR_TCIF2) {
    DMA1->LIFCR = DMA_LIFCR_CTCIF2;
    if (_trampoline[WIFI_UART_IRQ_TRAMPOLINE])
      ((void (*)(void))_trampoline[WIFI_UART_IRQ_TRAMPOLINE])();
  }
}

// ---------------------------------------------------------------------------
// Composite TIM8_UP_TIM13_IRQHandler.
//
// TIM8 (external module pulse timer) and TIM13 (crossfire notification timer)
// share IRQn TIM8_UP_TIM13_IRQn.  module_ports.cpp defines its handler as
// _tango2_extmodule_tim8_update_isr (via the renamed EXTMODULE_TIMER_IRQHandler
// macro in hal.h).  We own the real vector name and dispatch to both.
// ---------------------------------------------------------------------------
extern "C" void _tango2_extmodule_tim8_update_isr(void);

extern "C" void TIM8_UP_TIM13_IRQHandler(void)
{
  // TIM8: external module — checks TIM8->SR.UIF internally, safe to call unconditionally.
  _tango2_extmodule_tim8_update_isr();

  // TIM13: crossfire notification timer
  if (TIM13->SR & TIM_SR_UIF) {
    TIM13->SR &= ~TIM_SR_UIF;
    if (_trampoline[NOTIFICATION_TIMER_IRQ_TRAMPOLINE]) {
      ((void (*)(void))_trampoline[NOTIFICATION_TIMER_IRQ_TRAMPOLINE])();
      crossfire_set_xf_flag_from_isr();
    }
  }
}

// ---------------------------------------------------------------------------
// Crossfire wrapper task — just launches the blob entry point.
// The blob sets its own SP immediately, so this stack frame is discarded.
// ---------------------------------------------------------------------------
static void crossfire_wrapper_task(void)
{
  typedef void (*xf_entry_t)(void);
  // Thumb interworking: set bit 0 so BX stays in Thumb mode.
  xf_entry_t entry = (xf_entry_t)(CROSSFIRE_TASK_ADDRESS | 1u);
  entry();
  // Unreachable; crossfire main loop never returns.
  for (;;) { vTaskDelay(portMAX_DELAY); }
}

// ---------------------------------------------------------------------------
// crossfireIsPresent — flash not erased at the blob start address.
// ---------------------------------------------------------------------------
bool crossfireIsPresent(void)
{
  return (*(volatile uint32_t *)CROSSFIRE_TASK_ADDRESS) != 0xFFFFFFFFu;
}

// ---------------------------------------------------------------------------
// crossfireTaskStart — called once the FreeRTOS scheduler is running.
// ---------------------------------------------------------------------------
void crossfireTaskStart(void)
{
  if (!crossfireIsPresent())
    return;

  // Initialise shared memory block.
  memset((void *)SHARED_MEMORY_ADDRESS, 0, sizeof(CrossfireSharedData));
  crossfireSharedData.rtosApiVersion = RTOS_API_VERSION;

  // Build trampoline table.
  memset(_trampoline, 0, sizeof(_trampoline));
  _trampoline[RTOS_WAIT_FLAG_TRAMPOLINE]  = (uint32_t)&crsf_wait_flag;
  _trampoline[RTOS_CLEAR_FLAG_TRAMPOLINE] = (uint32_t)&crsf_clear_flag;
  crossfireSharedData.trampoline = _trampoline;

  // Create FreeRTOS event group.
  _event_group = xEventGroupCreateStatic(&_event_group_buf);

  // Assign synthetic flag handles: taskFlag[i] = i (maps to event bit i).
  for (uint8_t i = 0; i < TASK_FLAG_MAX; i++)
    crossfireSharedData.taskFlag[i] = i;

  // Crossfire task above the mixer (prio 5 > mixer prio 4).
  // configMAX_PRIORITIES = 6 to accommodate this.
  task_create(&_xf_task_id, crossfire_wrapper_task, "crsf",
              _xf_stack, CROSSFIRE_STACK_SIZE,
              (tskIDLE_PRIORITY + 5));
  T2LOG("blob: task started (api 0x%x, entry 0x%08lx)", (unsigned)RTOS_API_VERSION,
        (unsigned long)CROSSFIRE_TASK_ADDRESS);

  crossfireSdInit();
  tango2CyclesInit();
  T2LOG("blob: service task priority %u (menus %u), loop without sleep (taskYIELD)", (unsigned)SYSTEM_TASK_PRIO,
        (unsigned)MENUS_TASK_PRIO);
  task_create(&_sys_task_id, crossfire_system_task, "system", _sys_stack, SYSTEM_STACK_SIZE, SYSTEM_TASK_PRIO);
}

// ---------------------------------------------------------------------------
// crossfireSetXfFlag — signal the crossfire task (XF_TASK_FLAG) from task context.
// ---------------------------------------------------------------------------
void crossfireSetXfFlag(void)
{
  if (_xf_task_id._rtos_handle)
    xTaskNotifyGive(_xf_task_id._rtos_handle);
}

static inline void _crsf_kick_rx(void);   // defined with the serial driver below

// ---------------------------------------------------------------------------
// crossfireInjectSticks — copy the blob's stick values into the EdgeTX ADC pipeline.
// Called by the ADC read (every getADC(), also during the startup checks, before the mixer
// runs) and by crossfireUpdateChannels().
// ---------------------------------------------------------------------------
void crossfireInjectSticks(void)
{
  // Hall sensor stick values into the EdgeTX ADC pipeline.
  // tango2.json declares 4 null-ADC STICK inputs at indices 0-3; the ADC DMA never touches
  // those slots. sticks[0..3] are signed int16 from the blob. Same method as the FlySky
  // gimbal driver (flysky_gimbal_driver.cpp): a fixed offset only, no scaling; the span and
  // centre of each axis are measured per radio by Radio Setup -> Hardware -> Calibration.
  // Measured on the radio (STICKS.CSV, 2026-10-30): about +-10800 at the end stops, so the
  // offset must be > 11400 to stay positive (FlySky uses 4096 because its range is +-2048).
  uint16_t* adcVals = getAnalogValues();
  for (uint8_t i = 0; i < MAX_STICKS; i++) {
    // saturate instead of wrapping: a blob without its calibration may output values beyond the
    // expected +-10800, and a uint16 wrap-around would look like random jumps
    int32_t v = (int32_t)crossfireSharedData.sticks[i] + 16384;
    if (v < 0) v = 0;
    if (v > 32767) v = 32767;
    adcVals[i] = (uint16_t)v;
  }
}

// Upstream's hook (tasks/mixer_task.cpp, weak): called after every doMixerCalculations().
void customMixerActions()
{
  crossfireUpdateChannels();
}

// ---------------------------------------------------------------------------
// crossfireUpdateChannels — copy mixer channel outputs to shared memory.
// ---------------------------------------------------------------------------
void crossfireUpdateChannels(void)
{
  extern int16_t channelOutputs[];
  for (uint8_t i = 0; i < CROSSFIRE_CHANNELS_COUNT; i++)
    crossfireSharedData.channels[i] = channelOutputs[i];

  crossfireInjectSticks();

  _crsf_kick_rx();
}

// ---------------------------------------------------------------------------
// Virtual serial driver for the internal module port (see crossfire_driver.h).
//
// TX (EdgeTX -> blob): pulses/crossfire.cpp hands us one CRSF frame per mixer
// period (model ID, ping, bind, Lua frame, or RC channels).  Frames go to
// crsf_rx with the first byte forced to UART_SYNC, as FreedomTX does
// (crsfToSharedFIFO).  RC channel frames are dropped: the blob takes channels
// from shared memory and would otherwise see them twice.
//
// RX (blob -> EdgeTX): crsf_tx is exposed through copyRxBuffer; the frame
// "idle" callback is raised from _crsf_kick_rx() because the blob does not
// interrupt the host when it writes.
// ---------------------------------------------------------------------------
static void (*volatile _xf_idle_cb)(void*) = nullptr;
static void* volatile _xf_idle_param = nullptr;
static uint32_t _xf_rx_dropped;   // frames refused because crsf_rx was full

static void* xf_serial_init(void*, const etx_serial_init*)
{
  static uint8_t _ctx;   // any non-null token
  return &_ctx;
}

static void xf_serial_deinit(void*)
{
  _xf_idle_cb = nullptr;
  _xf_idle_param = nullptr;
}

#if defined(TANGO2_LOG)
// Trace of the CRSF frames between the radio and the blob, to see what a Lua tool (TBS Agent) sends and what comes
// back. Not the RC channels (never reach this point), the link statistics (0x14) or the battery (0x08), which repeat
// all the time; the 0x3A SD requests have their own lines. Per direction and frame type the first CRSF_TRACE_FIRST
// frames are logged with their first bytes, then only every CRSF_TRACE_EVERY-th (with the running count), so a
// periodic frame cannot use up the log before the tool is started; CRSF_TRACE_MAX lines in all per power-on.
#define CRSF_TRACE_MAX    400
#define CRSF_TRACE_FIRST  6
#define CRSF_TRACE_EVERY  64
static uint32_t _xf_cnt_to_blob, _xf_cnt_from_blob;   // frames seen (all types except the skipped ones)
static void crsfTrace(const char* dir, const uint8_t* f, uint32_t total)
{
  static uint16_t lines;
  static uint16_t perType[2][256];
  uint8_t type = f[2];
  bool toBlob = (dir[0] == '>');
  if (type == 0x14 || type == 0x08 || type == 0x3A) return;
  (toBlob ? _xf_cnt_to_blob : _xf_cnt_from_blob)++;
  uint16_t k = ++perType[toBlob ? 1 : 0][type];
  if (k > CRSF_TRACE_FIRST && (k % CRSF_TRACE_EVERY) != 0) return;
  if (lines >= CRSF_TRACE_MAX) {
    if (lines == CRSF_TRACE_MAX) { lines++; T2LOG("crsf trace: limit reached, no more lines"); }
    return;
  }
  lines++;
  char hex[3 * 12 + 1];
  uint32_t n = total < 12 ? total : 12;
  for (uint32_t i = 0; i < n; i++) snprintf(hex + 3 * i, 4, "%02x ", f[i]);
  hex[3 * n] = 0;
  T2LOG("crsf %s type 0x%02x n=%u: %s", dir, type, (unsigned)k, hex);
}
#else
#define crsfTrace(dir, f, total) do {} while (0)
#endif

static void xf_serial_sendBuffer(void*, const uint8_t* data, uint32_t size)
{
  // A buffer normally holds one frame, but walk it in case of several.
  while (size >= 4) {                       // addr, len, type, crc
    uint32_t total = (uint32_t)data[1] + 2;
    if (total > size || total < 4) break;   // malformed: drop the rest

    if (data[2] != CHANNELS_ID) {
      crsfTrace(">blob", data, total);
      if (!crossfireRxPushFrame(UART_SYNC, data + 1, total - 1)) {
        _xf_rx_dropped++;
        T2LOG("crsf_rx full: frame type 0x%02x dropped (total %lu)", data[2], (unsigned long)_xf_rx_dropped);
      }
    }
    data += total;
    size -= total;
  }
}

// ---------------------------------------------------------------------------
// crsf_tx demultiplexer.  The blob writes all its frames to crsf_tx.  _xf_pump()
// splits them: SD requests (type 0x3A) are kept for crossfireSdService(), which
// answers them in the menus task; everything else goes to a software ring that
// the virtual serial port below reads.  It runs from the mixer task (kick) and
// the menus task (service loop); a try-lock lets the second caller skip.
// ---------------------------------------------------------------------------
#define CRSF_TYPE_SD_REQUEST  0x3A
#define XF_RING_SIZE          256      // power of two

static uint8_t           _xf_ring[XF_RING_SIZE] __CCMRAM;
static volatile uint16_t _xf_ring_w;   // written by the pump
static volatile uint16_t _xf_ring_r;   // written by the reader

static inline uint16_t _xf_ring_avail(void) { return (_xf_ring_w - _xf_ring_r) & (XF_RING_SIZE - 1); }
static inline uint16_t _xf_ring_free(void)  { return (_xf_ring_r - _xf_ring_w - 1) & (XF_RING_SIZE - 1); }

static uint32_t _xf_cb_calls, _xf_pops;              // idle callbacks sent to EdgeTX, bytes EdgeTX has read (diagnostics)
static uint8_t _xf_asm[TELEMETRY_RX_PACKET_SIZE];   // frame being assembled
static uint8_t _xf_asm_pos;
static bool    _xf_asm_done;                         // complete, not yet delivered
static uint8_t _xf_sd_req[TELEMETRY_RX_PACKET_SIZE] __CCMRAM;
static uint8_t _xf_sd_len;
static volatile bool _xf_sd_pending;
static volatile uint32_t _xf_sd_arrived;               // cycle counter when the request was complete (log builds)
static volatile uint8_t _xf_pump_busy;

// Deliver the assembled frame.  False: nowhere to put it yet, try again later.
static bool _xf_deliver(void)
{
  uint32_t total = (uint32_t)_xf_asm[1] + 2;

  // USB Agent mode: frames for the PC go to the USB port (a copy of the others too); see agent_usb.h
  int toEdgeTx = tango2AgentFromBlob(_xf_asm, total);
  if (toEdgeTx < 0) return false;                 // the PC queue is full, offer the frame again later
  if (toEdgeTx == 0) {
    _xf_asm_pos = 0;
    _xf_asm_done = false;
    return true;
  }

  if (_xf_asm[2] == CRSF_TYPE_SD_REQUEST) {
    if (_xf_sd_pending) return false;
    memcpy(_xf_sd_req, _xf_asm, total);
    _xf_sd_len = total;
    _xf_sd_arrived = tango2Cycles();
    __sync_synchronize();                          // the request is complete before the service task sees the flag
    _xf_sd_pending = true;
  } else {
    if (_xf_ring_free() < total) return false;
    crsfTrace("<blob", _xf_asm, total);
    uint16_t w = _xf_ring_w;
    for (uint32_t i = 0; i < total; i++) {
      _xf_ring[w] = _xf_asm[i];
      w = (w + 1) & (XF_RING_SIZE - 1);
    }
    _xf_ring_w = w;
  }
  _xf_asm_pos = 0;
  _xf_asm_done = false;
  return true;
}

static void _xf_pump(void)
{
  if (__sync_lock_test_and_set(&_xf_pump_busy, 1)) return;

  for (;;) {
    if (_xf_asm_done && !_xf_deliver()) break;

    uint8_t byte;
    if (!crossfireSharedData.crsf_tx.pop(byte)) break;

    if (_xf_asm_pos == 0 && byte != UART_SYNC && byte != RADIO_ADDRESS && byte != MODULE_ADDRESS)
      continue;   // skip until a valid sync byte
    _xf_asm[_xf_asm_pos++] = byte;

    if (_xf_asm_pos >= 2) {
      uint32_t total = (uint32_t)_xf_asm[1] + 2;
      if (total < 4 || total > sizeof(_xf_asm)) {
        _xf_asm_pos = 0;                      // invalid length: resync
      } else if (_xf_asm_pos >= total) {
        _xf_asm_done = true;
      }
    }
  }

  __sync_lock_release(&_xf_pump_busy);
}

// Round trip of the blob's SD requests, in microseconds (log builds): the blob sends a request and waits for the reply,
// so one request costs what the radio takes to see it (queue), to answer it (service) and what the blob takes before
// the next one (turnaround: from our reply to the next request).
struct SdStats {
  uint32_t n, queueSum, queueMax, serviceSum, serviceMax, turnN, turnSum, turnMax;
  uint32_t lastDone;                               // cycle counter after the last reply, 0 = none
};
[[maybe_unused]] static SdStats _sdStats;

static inline uint32_t _us(uint32_t cycles) { return cycles / T2_CYCLES_PER_US; }

void crossfireSdStatsLog(void)
{
#if defined(TANGO2_LOG)
  const SdStats& s = _sdStats;
  if (!s.n) return;
  T2LOG("sd: round trip, %lu requests, us avg/max: queue %lu/%lu, service %lu/%lu, blob turnaround %lu/%lu",
        (unsigned long)s.n, (unsigned long)(s.queueSum / s.n), (unsigned long)s.queueMax,
        (unsigned long)(s.serviceSum / s.n), (unsigned long)s.serviceMax,
        (unsigned long)(s.turnN ? s.turnSum / s.turnN : 0), (unsigned long)s.turnMax);
  _sdStats = SdStats{};
#endif
}

// Answer pending SD requests from the blob. Runs in the service task only (the request handler keeps state).
void crossfireSdService(void)
{
  if (!_event_group) return;
  _xf_pump();
  if (!crossfireSdReady()) return;                 // card not initialised yet: the request waits in the pending slot
  while (_xf_sd_pending) {
#if defined(TANGO2_LOG)
    uint32_t c0 = tango2Cycles();
    uint32_t queue = _us(c0 - _xf_sd_arrived);
    if (_sdStats.lastDone) {
      uint32_t turn = _us(_xf_sd_arrived - _sdStats.lastDone);
      if (turn < 1000000u) {                       // a longer gap is a pause between transfers, not the blob's turnaround
        _sdStats.turnN++;
        _sdStats.turnSum += turn;
        if (turn > _sdStats.turnMax) _sdStats.turnMax = turn;
      }
    }
#endif
    // The blob waits on this flag after a request, whether or not there was a reply. As FreedomTX it is raised
    // except after a failed read or write (the blob then runs into its own timeout and repeats the block).
    if (crossfireSdRequest(_xf_sd_req, _xf_sd_len))
      xEventGroupSetBits(_event_group, 1u << CRSF_SD_TASK_FLAG);
    _xf_sd_pending = false;
#if defined(TANGO2_LOG)
    uint32_t c1 = tango2Cycles();
    uint32_t service = _us(c1 - c0);
    _sdStats.lastDone = c1 ? c1 : 1;
    _sdStats.n++;
    _sdStats.queueSum += queue;
    _sdStats.serviceSum += service;
    if (queue > _sdStats.queueMax) _sdStats.queueMax = queue;
    if (service > _sdStats.serviceMax) _sdStats.serviceMax = service;
    if (_sdStats.n >= 2048) crossfireSdStatsLog();
#endif
    _xf_pump();
  }
}

// The service task: frames from the blob, its SD requests, the USB Agent bridge (it returns at once when that mode is off).
[[maybe_unused]] static uint32_t _sysLoops, _sysGapMax;             // service task loop count and longest gap between two turns, us (log builds)
[[maybe_unused]] static uint32_t _stkChanges[4];                    // times each Hall value in shared memory changed since the last heartbeat (log builds)
[[maybe_unused]] static uint32_t _stkGapMin = 0xFFFFFFFF, _stkGapMax;   // gap between two changes of stick 0, us

// With the module port closed (the model does not use the internal Crossfire, e.g. an external ELRS) the telemetry of the
// blob has one reader only: crossfireServiceLoop() in the menus task. That loop does not run while the menus task sits in a
// blocking dialog, for instance pwrCheck() waiting for the "model still powered" confirmation at power-off (2 s of key
// press plus the dialog): crsf_tx fills up, the blob blocks, the sticks freeze and EEPROM_SAVE / POWER_OFF time out at
// shutdown (seen in the log of 2026-11-10). Nobody would read that telemetry, so after 200 ms without the menus loop it is
// dropped from here. SD requests and the USB Agent bridge keep their own path (_xf_deliver).
static volatile uint32_t _menusAlive10;             // get_tmr10ms() at the last crossfireServiceLoop(), 0 = never

static void _xf_dropIfMenusStalled(void)
{
#if defined(TANGO2_LOG)
  static bool reported;
#endif
  const uint32_t alive = _menusAlive10;
  if (_xf_idle_cb || !alive) return;                // port open (EdgeTX reads by itself), or the menus loop has not started yet
  const uint32_t idle10 = get_tmr10ms() - alive;
  if (idle10 < 20) {
#if defined(TANGO2_LOG)
    reported = false;
#endif
    return;
  }
  _xf_pump();                                       // blob -> ring; frames for the SD service / the PC stay out of the ring
  _xf_ring_r = _xf_ring_w;                          // the telemetry nobody reads
#if defined(TANGO2_LOG)
  if (!reported) {
    reported = true;
    T2LOG("crsf_tx: menus loop silent for %lu ms, blob telemetry dropped (module port closed)", (unsigned long)(idle10 * 10));
  }
#endif
}

static void crossfire_system_task()
{
  for (;;) {
#if defined(TANGO2_LOG)
    static uint32_t lastTurn;
    uint32_t turn = tango2Cycles();
    if (lastTurn) {
      uint32_t gap = _us(turn - lastTurn);
      if (gap > _sysGapMax) _sysGapMax = gap;
    }
    lastTurn = turn;
    _sysLoops++;
    {
      // How often the blob publishes new stick values: counts the changes seen by this loop (about every 6 us)
      static int16_t prev[4];
      static uint32_t lastChange0;
      for (int i = 0; i < 4; i++) {
        const int16_t v = crossfireSharedData.sticks[i];
        if (v != prev[i]) {
          prev[i] = v;
          _stkChanges[i]++;
          if (i == 0) {
            if (lastChange0) {
              const uint32_t g = _us(turn - lastChange0);
              if (g < _stkGapMin) _stkGapMin = g;
              if (g > _stkGapMax) _stkGapMax = g;
            }
            lastChange0 = turn;
          }
        }
      }
    }
#endif
    _xf_dropIfMenusStalled();
    crossfireSdService();
    tango2AgentService();
    taskYIELD();                                    // no sleep, as FreedomTX's systemTask (see the comment at SYSTEM_TASK_PRIO)
  }
}

static bool xf_serial_txCompleted(void*) { return true; }
static void xf_serial_waitForTxCompleted(void*) {}

static bool _xf_ring_pop(uint8_t& b)
{
  if (_xf_ring_r == _xf_ring_w) return false;
  b = _xf_ring[_xf_ring_r];
  _xf_ring_r = (_xf_ring_r + 1) & (XF_RING_SIZE - 1);
  _xf_pops++;
  return true;
}

static int xf_serial_getByte(void*, uint8_t* data)
{
  return _xf_ring_pop(*data) ? 1 : 0;
}

static int xf_serial_getBufferedBytes(void*)
{
  return (int)_xf_ring_avail();
}

static int xf_serial_copyRxBuffer(void*, uint8_t* buf, uint32_t len)
{
  uint32_t n = 0;
  while (n < len && _xf_ring_pop(buf[n])) n++;
  return (int)n;
}

static void xf_serial_clearRxBuffer(void*)
{
  _xf_ring_r = _xf_ring_w;
}

static uint32_t xf_serial_getBaudrate(void*) { return 0; }

static void xf_serial_setIdleCb(void*, void (*cb)(void*), void* param)
{
  _xf_idle_param = param;
  _xf_idle_cb = cb;
}

const etx_serial_driver_t CrossfireSharedSerialDriver = {
  .init = xf_serial_init,
  .deinit = xf_serial_deinit,
  .sendByte = nullptr,
  .sendBuffer = xf_serial_sendBuffer,
  .txCompleted = xf_serial_txCompleted,
  .waitForTxCompleted = xf_serial_waitForTxCompleted,
  .enableRx = nullptr,
  .getByte = xf_serial_getByte,
  .getLastByte = nullptr,
  .getBufferedBytes = xf_serial_getBufferedBytes,
  .copyRxBuffer = xf_serial_copyRxBuffer,
  .clearRxBuffer = xf_serial_clearRxBuffer,
  .getBaudrate = xf_serial_getBaudrate,
  .setBaudrate = nullptr,
  .setPolarity = nullptr,
  .setHWOption = nullptr,
  .setReceiveCb = nullptr,
  .setIdleCb = xf_serial_setIdleCb,
  .setBaudrateCb = nullptr,
};

// Tell EdgeTX there are bytes waiting in crsf_tx.  Cheap when the FIFO is
// empty; called once per mixer period (2-4 ms) so telemetry is not limited by the
// 50 ms service loop.  async_call_isr only pends a timer-daemon callback, which
// is also safe from task context on Cortex-M.
static inline void _crsf_kick_rx(void)
{
  _xf_pump();
  auto cb = _xf_idle_cb;
  if (cb && _xf_ring_avail()) {
    _xf_cb_calls++;
    // The callback ends in async_call_isr(): it queues a call to the timer task and ONLY THEN sets an
    // "already queued" flag that the called function clears again. That is safe from an interrupt but not from
    // a task: if the timer task runs between the queueing and the flag being set (a tick or any interrupt that
    // wakes it is enough), the flag stays set for good, EdgeTX never reads the ring again, crsf_tx fills up and
    // the blob blocks. Seen on the radio as the "silent" hangs (WEDGE in the log). Masking the interrupts makes
    // the two steps one.
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
      taskENTER_CRITICAL();
      cb(_xf_idle_param);
      taskEXIT_CRITICAL();
    } else {
      cb(_xf_idle_param);
    }
  }
}

// ---------------------------------------------------------------------------
// _crsf_drain_telemetry — assemble CRSF frames from crsf_tx FIFO and feed
// them into EdgeTX's telemetry parser.
//
// Frame format: [addr(1)] [len(1)] [payload...] [CRC(1)]
// Total size  = len + 2.  Valid sync bytes: UART_SYNC, RADIO_ADDRESS,
// MODULE_ADDRESS (from telemetry/crossfire.h).
// ---------------------------------------------------------------------------
static void _crsf_drain_telemetry(void)
{
  static uint8_t _buf[TELEMETRY_RX_PACKET_SIZE];
  static uint8_t _pos = 0;

  _xf_pump();
  uint8_t byte;
  while (_xf_ring_pop(byte)) {
    if (_pos == 0) {
      if (byte != UART_SYNC && byte != RADIO_ADDRESS && byte != MODULE_ADDRESS)
        continue;  // skip until valid sync byte
    }
    if (_pos < sizeof(_buf))
      _buf[_pos++] = byte;

    if (_pos >= 2) {
      uint8_t frame_total = _buf[1] + 2;
      if (frame_total < 3 || frame_total > sizeof(_buf)) {
        _pos = 0;  // invalid length — reset
        continue;
      }
      if (_pos >= frame_total) {
        processCrossfireTelemetryFrame(INTERNAL_MODULE, _buf, frame_total);
        _pos = 0;
      }
    }
  }
}

// ---------------------------------------------------------------------------
// crossfireServiceLoop — host-side service; call from a periodic task.
//
// Drains crsf_tx (crossfire → EdgeTX telemetry FIFO) and triggers the mixer
// when the crossfire blob sets mixer_schedule.
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// _crossfire_clamp_nvic_priorities — called once after the blob has completed
// its own init.  The blob sets the NVIC priorities itself (no FreeRTOS
// awareness): TIM13 = 14, EXTI15_10 = 13 (found by disassembly), both already
// below the FreeRTOS syscall ceiling.  This only intervenes if a different
// blob version picks something more urgent than configLIBRARY_MAX_SYSCALL
// (5), where our FromISR calls would be unsafe; it never changes a safe value.
// DMA1_Stream2 (priority 0) is intentionally left alone: its handler makes no
// FreeRTOS calls.
// ---------------------------------------------------------------------------
static void _crossfire_clamp_nvic_priorities(void)
{
  // TIM8_UP_TIM13_IRQn: shared vector for TIM8 (ext module) and TIM13 (blob).
  // EXTI15_10_IRQn: covers the blob's DIO lines 10-13.
  static const IRQn_Type irqs[] = { TIM8_UP_TIM13_IRQn, EXTI15_10_IRQn };
  for (IRQn_Type irq : irqs) {
    if (NVIC_GetPriority(irq) < configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY)
      NVIC_SetPriority(irq, configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY);
  }
}

uint8_t crossfireGetStickState(void) { return crossfireSharedData.stick_state; }
void crossfireSetStickState(uint8_t state) { crossfireSharedData.stick_state = state; }
void crossfireSetGimSelect(uint8_t gimbal) { crossfireSharedData.gim_select = gimbal; }
void crossfireSetRfOff(bool off)
{
  if (!_xf_task_id._rtos_handle) return;   // the blob is not running: nothing to switch
  if (off) setCrsfFlag(CRSF_FLAG_RF_OFF);
  else clearCrsfFlag(CRSF_FLAG_RF_OFF);
}
#if defined(TANGO2_LOG)
static void crossfireLogBlobState(const char* what);
#else
#define crossfireLogBlobState(what) do {} while (0)
#endif

uint8_t crossfireGetFlags(void) { return (uint8_t)crossfireSharedData.crsfFlag; }
uint8_t crossfireGetPc1(void) { return (GPIOC->ODR >> 1) & 1u; }
int16_t crossfireGetStick(uint8_t i) { return crossfireSharedData.sticks[i & 3]; }

void crossfireServiceLoop(void)
{
  {
    const uint32_t t = get_tmr10ms();
    _menusAlive10 = t ? t : 1;                      // the menus loop is running (see _xf_dropIfMenusStalled)
  }
  if (!_event_group)
    return;

  // Normal path: EdgeTX's CRSF module code reads crsf_tx through the virtual
  // serial driver (kicked at mixer rate; kicked here too).  If the internal
  // module is not set to CRSF the port is closed, so feed the frames straight
  // to the telemetry parser to keep link statistics alive.
  crossfireSdSetReady();   // the menus loop runs: edgeTxInit() is over, whatever became of the card
  tango2LedApply();   // the LED follows the model's internal module (board.cpp)
  tango2AgentLogState();
#if defined(TANGO2_LOG)
  tango2LedLogCheck();   // 1 s and 5 s after a hold
  {
    // Heartbeat every 10 s: when the menus task hangs, the last "alive" line dates the freeze (the
    // log is not written while the PC owns the SD card, so no beat in USB storage mode)
    static uint32_t lastBeat;
    uint32_t now = get_tmr10ms();
    if (now - lastBeat >= 1000 && getSelectedUsbMode() != USB_MASS_STORAGE_MODE) {
      lastBeat = now;
      crossfireLogBlobState("alive");
      T2LOG("  battery %u.%u V, free memory %lu bytes", (unsigned)(g_vbat100mV / 10), (unsigned)(g_vbat100mV % 10),
            (unsigned long)availableMemory());
      tango2LedLogRegs("heartbeat");
      // Service task: turns in the last 10 s and the longest wait between two of them (preempted by the mixer, the audio
      // task or the blob; with the menus task at the same priority it shares the CPU in 1 ms slices)
      T2LOG("  system task: %lu turns, longest gap %lu us", (unsigned long)_sysLoops, (unsigned long)_sysGapMax);
      // two lines: the log keeps 126 characters per line
      T2LOG("  sticks: value changes in this period %lu/%lu/%lu/%lu (axes 0-3)",
            (unsigned long)_stkChanges[0], (unsigned long)_stkChanges[1], (unsigned long)_stkChanges[2], (unsigned long)_stkChanges[3]);
      T2LOG("  sticks: axis 0 gap between changes min %lu us, max %lu us",
            (unsigned long)(_stkGapMin == 0xFFFFFFFF ? 0 : _stkGapMin), (unsigned long)_stkGapMax);
      lcdLogStats();
      for (int i = 0; i < 4; i++) _stkChanges[i] = 0;
      _stkGapMin = 0xFFFFFFFF;
      _stkGapMax = 0;
      _sysLoops = 0;
      _sysGapMax = 0;
      // Most stack each task has used so far (bytes used / size), to size the stacks (the CCM is tight).
      // task_get_stack_usage() returns the least free space ever seen.
      T2LOG("  stack used max: system %u/%u menus %u/%u mixer %u/%u audio %u/%u",
            task_get_stack_size(&_sys_task_id) - task_get_stack_usage(&_sys_task_id), task_get_stack_size(&_sys_task_id),
            task_get_stack_size(&menusTaskId) - task_get_stack_usage(&menusTaskId), task_get_stack_size(&menusTaskId),
            task_get_stack_size(&mixerTaskId) - task_get_stack_usage(&mixerTaskId), task_get_stack_size(&mixerTaskId),
            task_get_stack_size(&audioTaskId) - task_get_stack_usage(&audioTaskId), task_get_stack_size(&audioTaskId));
    }
  }
#endif
  {
    // Wedge detector and safety net: bytes waiting in crsf_tx for more than 2 s mean the host stopped taking them
    // (the blob then blocks when the FIFO is full). Report once and, if EdgeTX does not read, feed its parser
    // from here, as when the module port is closed. See the note in _crsf_kick_rx().
    static uint32_t pendSince;
    static bool reported;
    bool pending = crossfireSharedData.crsf_tx.widx != crossfireSharedData.crsf_tx.ridx;
    uint32_t now10 = get_tmr10ms();
    if (!pending) {
      pendSince = 0;
      reported = false;
    } else if (!pendSince) {
      pendSince = now10 ? now10 : 1;
    } else if ((now10 - pendSince) > 200) {
      if (!reported) {
        reported = true;
        crossfireLogBlobState("WEDGE crsf_tx not drained for 2 s");
      }
      _crsf_drain_telemetry();
    }
  }
#if defined(TANGO2_LOG)
  {
    // flag / calibration state changes of the blob
    static uint32_t lastFlags = 0xFFFFFFFFu;
    static uint8_t lastStickState = 0xFF;
    uint32_t flags = crossfireSharedData.crsfFlag;
    if (flags != lastFlags) {
      T2LOG("blob: crsfFlag 0x%02lx -> 0x%02lx", (unsigned long)(lastFlags & 0xFF), (unsigned long)(flags & 0xFF));
      lastFlags = flags;
    }
    uint8_t ss = crossfireSharedData.stick_state;
    if (ss != lastStickState) {
      T2LOG("blob: stick_state %u -> %u", lastStickState, ss);
      lastStickState = ss;
    }
  }
  tango2LogFlush(false);
#endif
  if (_xf_idle_cb)
    _crsf_kick_rx();
  else
    _crsf_drain_telemetry();

  // Once the blob has written its DIO trampoline entry, its peripheral init is
  // done.  Re-clamp NVIC priorities to the FreeRTOS-safe minimum (5) in case
  // the blob set them to a lower (higher-urgency) value.
  static bool _nvic_clamped = false;
  if (!_nvic_clamped && _trampoline[DIO_IRQ_TRAMPOLINE]) {
    _crossfire_clamp_nvic_priorities();
    _nvic_clamped = true;
  }

  // The blob asks for an update / a reboot into the TBS bootloader (it has prepared the backup
  // registers itself): show the download screen, save our data and reset, as FreedomTX
  // systemTask() does (2 s). Same on TBS's own EdgeTX port (icon, 500 ms, NVIC_SystemReset).
  if (isCrsfFlag(CRSF_FLAG_SHOW_BOOTLOADER_ICON)) {
    lcdOn();
    drawDownload(isCrsfFlag(CRSF_FLAG_XF_UPDATE_REQUIRED));
    storageDirty(EE_GENERAL | EE_MODEL);
    storageCheck(true);
    for (uint32_t i = 0; i < 2000; i++) {
      WDG_RESET();
      vTaskDelay(pdMS_TO_TICKS(1));
    }
    NVIC_SystemReset();
  }

  // mixer_schedule: blob signals it's ready for new channel data.
  // The EdgeTX mixer scheduler runs on its own (period set by the CRSF module
  // code / blob timing sync, 4 ms by default); just clear the flag.
  if (isMixerScheduled())
    clearMixerScheduled();
}

void crossfireWaitReady(uint32_t timeout10ms)
{
  if (!_event_group) return;                       // blob not started
  uint32_t t0 = get_tmr10ms();
  bool waited = false;
  while (crossfireSharedData.stick_state == 0 && (uint32_t)(get_tmr10ms() - t0) < timeout10ms) {
    waited = true;                                 // the service task answers the blob meanwhile
    WDG_RESET();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (waited) {
    T2LOG("blob: waited %lu ms for the first stick data, stick_state %u", (unsigned long)(get_tmr10ms() - t0) * 10,
          (unsigned)crossfireSharedData.stick_state);
  }
}

// ---------------------------------------------------------------------------
// crossfireShutdown — signal the blob to stop RF and wait for acknowledgement.
//
// Must be called while the FreeRTOS scheduler is still running (before
// SysTick->CTRL=0).  The blob clears CRSF_FLAG_POWER_OFF once RF is off and
// its state is saved.  vTaskDelay(1) yields so the crossfire task (prio 5)
// can run; the calling task (menus, prio 1) is preempted each tick.
// Mirrors FreedomTX crossfirePowerOff() (crossfire.cpp:288), timeout 2 s.
// ---------------------------------------------------------------------------
#if defined(TANGO2_LOG)
// State that tells a blob that is alive from one that is stuck: crsf_tx indices (the blob blocks when
// the host does not drain it), the first stick value (changes while the blob runs) and the LED hold.
static void crossfireLogBlobState(const char* what)
{
  // Short lines, the important fields first (a long line gets cut when pasted).
  T2LOG("%s: flag 0x%02lx tx w/r %lu/%lu ring r/w %u/%u sdpend %d asm %d/0x%02x cb %d led %d stk0 %d", what,
        (unsigned long)(crossfireSharedData.crsfFlag & 0xFF), (unsigned long)crossfireSharedData.crsf_tx.widx,
        (unsigned long)crossfireSharedData.crsf_tx.ridx, (unsigned)_xf_ring_r, (unsigned)_xf_ring_w,
        (int)_xf_sd_pending, (int)_xf_asm_done, (unsigned)_xf_asm[2], (int)(_xf_idle_cb != nullptr),
        (int)tango2LedIsHeld(), (int)crossfireSharedData.sticks[0]);
  const CrossfireModuleStatus& ms = crossfireModuleStatus[INTERNAL_MODULE];
  T2LOG("  frames >%lu <%lu rxdrop %lu cbcalls %lu pops %lu busy %d lua %lu/%u", (unsigned long)_xf_cnt_to_blob,
        (unsigned long)_xf_cnt_from_blob, (unsigned long)_xf_rx_dropped, (unsigned long)_xf_cb_calls,
        (unsigned long)_xf_pops, (int)_xf_pump_busy,
#if defined(LUA)
        (unsigned long)luaGetMemUsed(lsScripts), (unsigned)luaState
#else
        0UL, 0U
#endif
        );
  T2LOG("  model '%.10s' int type %u proto %u, module '%.12s' %u.%u.%u q%d", g_model.header.name,
        (unsigned)g_model.moduleData[INTERNAL_MODULE].type, (unsigned)moduleState[INTERNAL_MODULE].protocol,
        ms.name, (unsigned)ms.major, (unsigned)ms.minor, (unsigned)ms.revision, (int)ms.queryCompleted);
}
#endif

// ---------------------------------------------------------------------------
// crossfireSaveConfig — ask the blob to save its configuration (EEPROM_SAVE) and serve its SD
// requests until it is done (/CROSSFIRE/EEPROM.bin).  The SD card must still be mounted:
// edgeTxClose() unmounts it, so the normal shutdown calls this BEFORE edgeTxClose(), as FreedomTX
// does (tasks.cpp).  Only runs once per power cycle.
// ---------------------------------------------------------------------------
void crossfireSaveConfig(void)
{
  static bool done = false;
  if (done || !crossfireIsPresent() || !_xf_task_id._rtos_handle)
    return;

  // crossfireSdReady(): the service answers the blob's SD requests only once edgeTxInit() has brought the card up
  // (power off during the startup animation): a save asked for before that waits for nobody, 1 s, and leaves the
  // blob stuck in it, so POWER_OFF times out too (2 s).
  if (getSelectedUsbMode() != USB_MASS_STORAGE_MODE && sdMounted() && crossfireSdReady()) {
    // The blob writes its EEPROM.bin backup through 0x3A requests: serve them while waiting.
    // It clears the flag when done (static analysis: it reads it in its main loop at 0x080C0D20,
    // saves, clears at 0x080C4674/4822).  Up to 1 s, as FreedomTX (a save takes ~0.2 s).
    setCrsfFlag(CRSF_FLAG_EEPROM_SAVE);
    TickType_t start = xTaskGetTickCount();
    T2LOG("save config: EEPROM_SAVE set");
    crossfireLogBlobState("save config before");
    while (isCrsfFlag(CRSF_FLAG_EEPROM_SAVE) && (xTaskGetTickCount() - start) < pdMS_TO_TICKS(1000)) {
      WDG_RESET();
      vTaskDelay(pdMS_TO_TICKS(1));                // the service task answers the blob's SD requests
    }
    T2LOG("save config: EEPROM_SAVE %s after %lu ms, crsfFlag 0x%02lx", isCrsfFlag(CRSF_FLAG_EEPROM_SAVE) ? "TIMEOUT" : "done",
          (unsigned long)((xTaskGetTickCount() - start) * portTICK_PERIOD_MS), (unsigned long)(crossfireSharedData.crsfFlag & 0xFF));
    if (isCrsfFlag(CRSF_FLAG_EEPROM_SAVE)) crossfireLogBlobState("save config TIMEOUT");
    T2LOG_TIME("save config");
    T2LOG_FILE("/CROSSFIRE/EEPROM.bin");
    done = true;
  } else {
    T2LOG("save config: skipped (usb mode %d, sd mounted %d, sd service ready %d)", (int)getSelectedUsbMode(), (int)sdMounted(),
          (int)crossfireSdReady());
  }
}

// Stop the blob task at shutdown, so it cannot touch the LED again.  ISRs keep running.
void crossfireSuspend(void)
{
  if (!_xf_task_id._rtos_handle) return;
  vTaskSuspend(_xf_task_id._rtos_handle);
  T2LOG("blob: task suspended");
}

void crossfireShutdown(void)
{
  if (!crossfireIsPresent())
    return;
  // boardOff() can run before crossfireTaskStart() (radio woken by USB, no
  // power button press): the blob is not running and shared memory is still
  // uninitialised, so there is nothing to wait for.
  if (!_xf_task_id._rtos_handle)
    return;

  // Normally already done before edgeTxClose(); this covers the shutdowns that do not go through
  // it (power off during the startup animation or the throttle warning), with the SD still mounted.
  crossfireSaveConfig();

  if (isCrsfFlag(CRSF_FLAG_RF_OFF))
    return;  // RF already off, nothing to wait for
  setCrsfFlag(CRSF_FLAG_POWER_OFF);
  TickType_t offStart = xTaskGetTickCount();
  while (isCrsfFlag(CRSF_FLAG_POWER_OFF) && (xTaskGetTickCount() - offStart) < pdMS_TO_TICKS(2000)) {
    WDG_RESET();
    vTaskDelay(pdMS_TO_TICKS(1));
  }
  if (isCrsfFlag(CRSF_FLAG_POWER_OFF)) crossfireLogBlobState("POWER_OFF TIMEOUT");
  T2LOG("shutdown: POWER_OFF %s after %lu ms, crsfFlag 0x%02lx", isCrsfFlag(CRSF_FLAG_POWER_OFF) ? "TIMEOUT" : "done",
        (unsigned long)((xTaskGetTickCount() - offStart) * portTICK_PERIOD_MS), (unsigned long)(crossfireSharedData.crsfFlag & 0xFF));
}
