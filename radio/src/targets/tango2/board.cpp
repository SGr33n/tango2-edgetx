/*
 * Copyright (C) EdgeTX
 *
 * Based on code named
 *   opentx - https://github.com/opentx/opentx
 *   FreedomTX (TBS) - https://github.com/tbs-fpv/freedomtx
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * Modified for the TBS Tango 2, Copyright (C) 2026 Sergio de Falco
 *   (changes 2026-06 .. 2026-11, see the git history)
 */

#include "stm32_hal_ll.h"
#include "stm32_gpio.h"

#include "hal/adc_driver.h"
#include "hal/trainer_driver.h"
#include "hal/module_port.h"
#include "hal/abnormal_reboot.h"
#include "hal/rotary_encoder.h"
#include "hal/usb_driver.h"
#include "hal/gpio.h"
#include "hal/rgbleds.h"

#include "board.h"
#include "boards/generic_stm32/module_ports.h"
#include "boards/generic_stm32/analog_inputs.h"
#include "boards/generic_stm32/rgb_leds.h"

#include "debug.h"
#include "rtc.h"

#if defined(RADIO_TANGO2) && !defined(BOOT)
#include "crossfire_driver.h"
#include "tango2_log.h"
#include "fw_version.h"
#endif

#include "timers_driver.h"
#include "dataconstants.h"
#include "trainer.h"

#if defined(BOOT)

#if defined(ROTARY_ENCODER_NAVIGATION)
void boardBLInit()
{
  rotaryEncoderInit();
}
#endif

#endif // BOOT

#if !defined(BOOT)
  #include "edgetx.h"
#endif

HardwareOptions hardwareOptions;

#if !defined(BOOT)
static void dbgHex(char* d, uint32_t v)
{
  for (int i = 7; i >= 0; i--) { d[i] = "0123456789ABCDEF"[v & 15]; v >>= 4; }
  d[8] = 0;
}

// Hard fault: show the faulting address and fault registers on the display, then switch
// the radio off after ~30 s (with USB power it just stays here, the watchdog restarts it).
void lcdFaultAbort();
void lcdFaultFlush();
extern "C" void tango2DbgFaultC(unsigned pc, unsigned lr)
{
  char t[24];
  lcdFaultAbort();
  lcdClear();
  lcdDrawText(0, 1, "HARDFAULT", 0);
  lcdDrawText(0, 10, "PC", 0);    dbgHex(t, pc);                    lcdDrawText(24, 10, t, 0);
  lcdDrawText(0, 19, "LR", 0);    dbgHex(t, lr);                    lcdDrawText(24, 19, t, 0);
  lcdDrawText(0, 28, "CFSR", 0);  dbgHex(t, SCB->CFSR);             lcdDrawText(30, 28, t, 0);
  lcdDrawText(0, 37, "HFSR", 0);  dbgHex(t, SCB->HFSR);             lcdDrawText(30, 37, t, 0);
  lcdDrawText(0, 46, "BFAR", 0);  dbgHex(t, SCB->BFAR);             lcdDrawText(30, 46, t, 0);
  lcdRefresh(false);
  lcdFaultFlush();

  GPIOB->MODER = (GPIOB->MODER & ~(3u << 24)) | (1u << 24);   // PB12 (power latch) as output
  for (volatile uint32_t i = 0; i < 400000000u; i++) { IWDG->KR = 0xAAAA; }
  GPIOB->ODR &= ~(1u << 12);                                  // power off (no effect on USB power)
  NVIC_SystemReset();                                          // still powered (USB): restart
}
#endif

#if !defined(BOOT)

#if defined(PWR_BUTTON_PRESS)
// Backup SRAM word that survives the software reset (and the TBS bootloader,
// which only touches indices 0..7). Set by boardOff() when USB is plugged.
static constexpr uint32_t BKREG_CHARGE_IDX = 10;
static constexpr uint32_t CHARGE_MAGIC = 0x43484721;  // 'CHG!'

#if defined(LED_STRIP_GPIO)
static void tango2LedColour(uint8_t red, uint8_t green, uint8_t blue);   // defined below
static void tango2LedHold(uint8_t red, uint8_t green, uint8_t blue);   // show a colour and keep it (the blob cannot change it)
static bool tango2LedRelease();   // give the LED back to the blob; true if it was held
#else
static inline void tango2LedColour(uint8_t, uint8_t, uint8_t) {}
static inline void tango2LedHold(uint8_t, uint8_t, uint8_t) {}
static inline bool tango2LedRelease() { return false; }
#endif

static void bkpAccess()
{
  RCC->APB1ENR |= RCC_APB1ENR_PWREN;
  PWR->CR |= PWR_CR_DBP;
  PWR->CSR |= PWR_CSR_BRE;
  while (!(PWR->CSR & PWR_CSR_BRR)) {}
  RCC->AHB1ENR |= RCC_AHB1ENR_BKPSRAMEN;
  (void)RCC->AHB1ENR;  // dummy read: clock-enable delay
}

static uint32_t bkpRead(uint32_t idx)
{
  bkpAccess();
  return *(volatile uint32_t*)(BKPSRAM_BASE + idx * 4);
}

static void bkpWrite(uint32_t idx, uint32_t v)
{
  bkpAccess();
  *(volatile uint32_t*)(BKPSRAM_BASE + idx * 4) = v;
}

// Software reset with USB plugged: boardOff() cannot really cut the power then
// (VBUS keeps the MCU alive and PB.14 is not a WKUP pin, so standby would never
// wake up). Same approach as FreedomTX: reset, keep the radio latched, LCD off,
// and wait for either a power button press (boot normally) or USB removal.
// Also used when the USB cable is plugged into a radio that is off (cold start, as
// FreedomTX runPwrOffCharging() and the Jumper/TBS charging loop of EdgeTX): then the
// power button is not released here, so the normal startup animation sees the press.
// One 10 ms step. Once the 10 ms tick is seen running the CPU sleeps (WFI) until it ticks
// instead of spinning: less current taken from the USB port while the battery charges.
static void chargingTick()
{
  static bool tickWorks = false;
  const uint32_t t0 = get_tmr10ms();
  if (tickWorks) {
    while (get_tmr10ms() == t0) {
      WDG_RESET();
      __WFI();
    }
    return;
  }
  delay_ms(10);
  if (get_tmr10ms() != t0) tickWorks = true;
}

static void powerOffCharging(bool waitRelease)
{
  uint8_t pressedCnt = 0;
  // Charging LED as FreedomTX runPwrOffCharging(): red while charging, green once the
  // charger reports "done" for CHARGING_TO_CHARGED_DELAY (5 s).
  enum { LED_NONE, LED_RED, LED_GREEN } ledState = LED_NONE;
  uint32_t lastCharging = get_tmr10ms();
  while (usbPlugged()) {
    WDG_RESET();
    if (usbChargerLed()) {
      lastCharging = get_tmr10ms();
      if (ledState != LED_RED) { tango2LedColour(25, 0, 0); ledState = LED_RED; }
    } else if (ledState != LED_GREEN && get_tmr10ms() - lastCharging >= 500) {
      tango2LedColour(0, 25, 0);
      ledState = LED_GREEN;
    }
    pressedCnt = pwrPressed() ? pressedCnt + 1 : 0;
    if (pressedCnt >= 30) {         // about 300 ms, as FreedomTX (3 x 100 ms)
      // wait for release so the startup does not see a "power off" press
      if (waitRelease)
        while (pwrPressed()) WDG_RESET();
      return;                       // continue with a normal boot
    }
    chargingTick();
  }

  // USB removed while "off": really power down
  pwrOff();
  __disable_irq();
  while (1) WDG_RESET();
}
#endif

#if defined(PWR_BUTTON_PRESS)
// First boot after a (re)flash: the TBS bootloader jumps to the app without a reset, so the
// app sees a plain power-on and would stay "off" when only the USB cable is plugged.
// FreedomTX starts by itself after an update; do the same. The firmware is identified by
// a checksum of the whole app area, kept in backup SRAM (the bootloader only uses 0..7).
static constexpr uint32_t BKREG_FWID_IDX = 11;
static bool firstBootAfterFlash = false;
bool tango2FirstBootAfterFlash() { return firstBootAfterFlash; }

// Boot that follows a shutdown with the USB cable plugged: boardOff() resets the MCU to wait in
// powerOffCharging(), so the reset cause is "software" although the user is starting the radio with
// the power key. Stock edgeTxInit() skips the startup animation after a software reset: this flag
// tells it to treat the boot as a cold start.
static bool chargeBoot = false;
bool tango2ChargeBoot() { return chargeBoot; }

static uint32_t firmwareId()
{
  // whole app area (720 KB, ~10 ms): hashing only the first 256 KB missed builds whose
  // changes were all further up in the image
  const uint32_t* p = (const uint32_t*)0x0800C000;
  uint32_t h = 0x811C9DC5u;
  for (unsigned i = 0; i < (0xB4000) / 4; i++) h = (h ^ p[i]) * 16777619u;
  return h ? h : 1;
}
#endif

#if defined(RADIO_TANGO2) && !defined(BOOT)
static etx_hal_adc_driver_t tango2AdcDriver;
static void tango2AdcWait()
{
  _adc_driver.wait_completion();
  crossfireInjectSticks();
}
#endif

#if defined(LED_STRIP_GPIO) && !defined(BOOT)
// Same as FreedomTX ledInit() (targets/tbs/led_driver.cpp): one-time setup of PB.11 as TIM2_CH4,
// TIM2 at 800 kHz (84 MHz / 93) and DMA1 stream 6 channel 3, and then nothing: no periodic
// frames. The Crossfire blob drives the status LED through this setup (it does not configure
// the pin nor the DMA control register itself). EdgeTX's generic RGB LED driver (periodic
// refresh timer) is not used: its frames collided with the blob's (random colours), and
// leaving the strip unconfigured keeps the LED dark.
static void tango2LedInit()
{
  RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN | RCC_AHB1ENR_DMA1EN;
  RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;
  (void)RCC->APB1ENR;

  // PB.11: alternate function 1 (TIM2), push-pull, 25 MHz, pull-down
  GPIOB->AFR[1] = (GPIOB->AFR[1] & ~(0xFu << 12)) | (1u << 12);
  GPIOB->MODER = (GPIOB->MODER & ~(3u << 22)) | (2u << 22);
  GPIOB->OTYPER &= ~(1u << 11);
  GPIOB->OSPEEDR = (GPIOB->OSPEEDR & ~(3u << 22)) | (1u << 22);
  GPIOB->PUPDR = (GPIOB->PUPDR & ~(3u << 22)) | (2u << 22);

  DMA1_Stream6->CR &= ~DMA_SxCR_EN;
  TIM2->CR1 &= ~TIM_CR1_CEN;
  TIM2->PSC = 0;
  TIM2->ARR = 92;
  TIM2->CCER |= TIM_CCER_CC4E;
  TIM2->BDTR = TIM_BDTR_MOE;
  TIM2->CCMR2 = TIM_CCMR2_OC3M_2 | TIM_CCMR2_OC3M_0;           // force output high
  TIM2->EGR = 1;                                               // restart
  TIM2->DIER |= TIM_DIER_CC4DE;                                // DMA request on CC4
  TIM2->CCMR2 = TIM_CCMR2_OC4M_2 | TIM_CCMR2_OC4M_1 | TIM_CCMR2_OC4PE;   // PWM mode 1, preload
  DMA1_Stream6->CR = DMA_SxCR_CHSEL_0 | DMA_SxCR_CHSEL_1 |     // channel 3
                     DMA_SxCR_DIR_0 | DMA_SxCR_MINC | DMA_SxCR_PSIZE_1 | DMA_SxCR_MSIZE_1;
}

#if __has_include("tango2_buildtime.h")
#include "tango2_buildtime.h"   // optional, written by the build script: build id and time, only for the log
#endif

#if defined(PWR_BUTTON_PRESS)
// One WS2812 frame, same as FreedomTX ledSetColour() (tbs/led_driver.cpp): 24 bits GRB, MSB
// first, compare value 66 for a 1 and 24 for a 0 (ARR 92), 280 us reset gap, DMA1 stream 6 ->
// TIM2->CCR4. FreedomTX uses it for the power-off charging LED (red = charging, green = full),
// when the Crossfire blob is not running yet. Never call it once the blob runs (it owns TIM2).
static uint32_t tango2LedBits[25] __DMA;

// The blob rewrites the LED all the time (it breathes). To keep a colour of ours on it during an
// alert (red, as stock EdgeTX does with its status LED) the blob's frames are cut off: no DMA request
// from the LED timer, and the pin is a plain output held low (the WS2812 keeps the colour it last
// latched). Release gives it back. Verified on the radio (builds 76 and 77, throttle and switch
// warnings). Only used after start-up: the blob sets the LED timer up once, about 0.5 s after boot,
// and would undo a hold made before.
static bool tango2LedHeld;
static uint32_t tango2LedHeldDier;
static uint8_t tango2LedHeldRgb[3];
bool tango2LedIsHeld() { return tango2LedHeld; }

static void tango2LedSendFrame(uint8_t red, uint8_t green, uint8_t blue)
{
  uint32_t rgb = ((uint32_t)green << 16) | ((uint32_t)red << 8) | blue;
  DMA1_Stream6->CR &= ~DMA_SxCR_EN;
  TIM2->CCR4 = 0;
  for (int i = 0; i < 24; i++)
    tango2LedBits[i] = (rgb & (1u << (23 - i))) ? 66 : 24;
  tango2LedBits[24] = 0;
  delay_us(300);                                  // reset gap (>= 280 us)
  TIM2->CR1 &= ~TIM_CR1_CEN;
  DMA1->HIFCR = DMA_HIFCR_CTCIF6 | DMA_HIFCR_CHTIF6 | DMA_HIFCR_CTEIF6 |
                DMA_HIFCR_CDMEIF6 | DMA_HIFCR_CFEIF6;
  DMA1_Stream6->PAR = (uint32_t)&TIM2->CCR4;
  DMA1_Stream6->M0AR = (uint32_t)tango2LedBits;
  DMA1_Stream6->NDTR = 25;
  DMA1_Stream6->CR |= DMA_SxCR_EN;
  TIM2->CR1 |= TIM_CR1_CEN;
}

static bool tango2LedRelease()
{
  if (!tango2LedHeld) return false;
  GPIOB->MODER = (GPIOB->MODER & ~(3u << 22)) | (2u << 22);   // alternate function: TIM2 again
  TIM2->DIER = (TIM2->DIER & ~TIM_DIER_CC4DE) | (tango2LedHeldDier & TIM_DIER_CC4DE);
  tango2LedHeld = false;
  return true;
}

// Show a colour for a moment and let the blob take the LED back at once (charging LED, shutdown).
static void tango2LedColour(uint8_t red, uint8_t green, uint8_t blue)
{
  tango2LedRelease();                             // a frame needs the timer to drive the pin
  tango2LedSendFrame(red, green, blue);
}

static void tango2LedHold(uint8_t red, uint8_t green, uint8_t blue)
{
  tango2LedRelease();
  tango2LedSendFrame(red, green, blue);
  delay_us(100);                                  // let the frame being sent finish (25 bits)
  tango2LedHeldDier = TIM2->DIER;
  TIM2->DIER &= ~TIM_DIER_CC4DE;
  GPIOB->BSRR = 1u << (11 + 16);                  // PB.11 low
  GPIOB->MODER = (GPIOB->MODER & ~(3u << 22)) | (1u << 22);   // general purpose output
  tango2LedHeldRgb[0] = red;
  tango2LedHeldRgb[1] = green;
  tango2LedHeldRgb[2] = blue;
  tango2LedHeld = true;
}
#endif
#endif

void boardInit()
{
  LL_APB2_GRP1_EnableClock(LL_APB2_GRP1_PERIPH_SYSCFG);

  delaysInit();
  timersInit();
  __enable_irq();

  usbInit();

  pwrInit();
#if defined(PWR_BUTTON_PRESS)
  {
    // Revision from the HW_ID the TBS bootloader wrote to backup SRAM index 4 (HW_ID_RADIO):
    // 0x0004000R, R = board revision. Anything else stays "unknown" (0).
    uint32_t hwId = bkpRead(4);
    hardwareOptions.pcbrev = ((hwId & ~0xFFu) == 0x00040000u) ? (hwId & 0x0F) : PCBREV_Tango2_Unknown;
  }
#endif
  boardInitModulePorts();

  keysInit();

#if defined(ROTARY_ENCODER_NAVIGATION)
  rotaryEncoderInit();
#endif

#if defined(RADIO_TANGO2) && !defined(BOOT)
  // The stick inputs have no ADC channel: the values come from the Crossfire blob. Feed them
  // into the pipeline at the end of every ADC read, so they are valid also in the startup
  // checks (throttle warning) which run before the mixer task.
  tango2AdcDriver = _adc_driver;
  tango2AdcDriver.wait_completion = tango2AdcWait;
  if (!adcInit(&tango2AdcDriver))
#else
  if (!adcInit(&_adc_driver))
#endif
    TRACE("adcInit failed");

  lcdInit();
  audioInit();

#if defined(LED_STRIP_GPIO)
  tango2LedInit();
#endif

#if defined(HAPTIC)
  hapticInit();
#endif

#if defined(DEBUG)
  DBGMCU->APB1FZ = 0x00E009FF;
  DBGMCU->APB2FZ = 0x00070003;
#endif

#if defined(PWR_BUTTON_PRESS)
  if (WAS_RESET_BY_WATCHDOG_OR_SOFTWARE()) {
    pwrOn();
  }
#endif

#if defined(TANGO2_BUILD_ID)
  T2LOG("build %s, compiled %04d-%02d-%02d %02d:%02d:%02d", TANGO2_BUILD_ID, TANGO2_BUILD_YEAR,
        TANGO2_BUILD_MONTH, TANGO2_BUILD_DAY, TANGO2_BUILD_HOUR, TANGO2_BUILD_MIN, TANGO2_BUILD_SEC);
#endif
  T2LOG("firmware: %s", vers_stamp);
  T2LOG("boot: pcbrev %d, reset by watchdog/software %d, power button pressed %d, usb %d",
        (int)hardwareOptions.pcbrev, (int)WAS_RESET_BY_WATCHDOG_OR_SOFTWARE(), (int)pwrPressed(), (int)usbPlugged());

#if defined(USB_CHARGER)
  usbChargerInit();
#endif

#if defined(RTCLOCK)
  rtcInit();
  T2LOG_TIME("boot after rtcInit");
#endif

  backlightInit();

#if defined(GUI)
  lcdSetContrast(true);
#endif

#if defined(PWR_BUTTON_PRESS)
  {
    uint32_t id = firmwareId();
    firstBootAfterFlash = (bkpRead(BKREG_FWID_IDX) != id);
    if (firstBootAfterFlash) bkpWrite(BKREG_FWID_IDX, id);
  }
  bool chargeRequested = (bkpRead(BKREG_CHARGE_IDX) == CHARGE_MAGIC);
  if (chargeRequested) bkpWrite(BKREG_CHARGE_IDX, 0);
  if (chargeRequested && WAS_RESET_BY_SOFTWARE()) {
    // usbPlugged() is debounced over consecutive calls: let it settle
    for (int i = 0; i < 4; i++) {
      usbPlugged();
      delay_ms(10);
    }
    if (usbPlugged()) {
      lcdOff();
      // key still held on return: the normal startup animation follows, as after a cold start
      powerOffCharging(false);
      chargeBoot = true;
      T2LOG("boot: from power-off charging, startup animation as a cold start");
    }
  }
  else if (!chargeRequested && !firstBootAfterFlash && !WAS_RESET_BY_WATCHDOG_OR_SOFTWARE() &&
           !pwrPressed()) {
    // Cold start without the power key: the USB cable woke up the MCU of a radio that is
    // off (FreedomTX and the TBS/Jumper EdgeTX code go to power-off charging here too).
    for (int i = 0; i < 4; i++) {
      usbPlugged();
      delay_ms(10);
    }
    if (usbPlugged()) {
      lcdOff();
      powerOffCharging(false);
    }
  }
#endif
}

#endif // !BOOT

#if defined(PWR_BUTTON_PRESS) && !defined(BOOT) && !defined(SIMU)
// Status LED, stock EdgeTX logic (STATUS_LEDS, colours per phase in Radio Setup). The LED is the
// blob's WS2812, so EdgeTX's ledRed()/ledGreen()/ledBlue() only remember the colour and it is shown
// (tango2LedHold, which cuts the blob's frames) when the LED is ours:
//  - the model's internal module is not Crossfire (external module, or none): the blob has nothing to
//    say, its "searching" breathing would be misleading;
//  - an alert is on (LED_ERROR_BEGIN/END, throttle and switch warnings), also with the Crossfire.
// Otherwise the LED goes back to the blob (link state). Applied from the menus task only.
static uint8_t tango2StatusRgb[3];
static bool tango2StatusSet;
static bool tango2LedAlert;

static void tango2StatusColour(uint8_t red, uint8_t green, uint8_t blue)
{
  tango2StatusRgb[0] = red;
  tango2StatusRgb[1] = green;
  tango2StatusRgb[2] = blue;
  tango2StatusSet = true;
  tango2LedApply();
}

void ledRed()   { tango2StatusColour(25, 0, 0); }
void ledGreen() { tango2StatusColour(0, 25, 0); }
void ledBlue()  { tango2StatusColour(0, 0, 25); }
void ledOff()   { tango2StatusColour(0, 0, 0); }
// The boot colour is the blob's own: nothing to remember (the generic weak one would store "off")
void ledBoot()  {}

#if defined(TANGO2_LOG)
// What the blob could have undone after a hold (a yellow LED seen once after a cold start although the log said
// "held green"): PB.11 mode (1 = our output, 2 = the timer's alternate function), the timer's DMA request, the
// DMA stream and the timer. Logged at the hold, then once 1 s and once 5 s later, and in every heartbeat.
static uint32_t tango2LedHoldTick;
static uint8_t tango2LedChecks;

void tango2LedLogRegs(const char* when)
{
  T2LOG("led regs %s: held %d, PB11 mode %u, TIM2 CC4DE %u CEN %u, DMA1_S6 EN %u NDTR %u", when, (int)tango2LedHeld,
        (unsigned)((GPIOB->MODER >> 22) & 3u), (unsigned)((TIM2->DIER >> 12) & 1u), (unsigned)(TIM2->CR1 & 1u),
        (unsigned)(DMA1_Stream6->CR & 1u), (unsigned)DMA1_Stream6->NDTR);
}

void tango2LedLogCheck()
{
  if (!tango2LedHeld || tango2LedChecks >= 2) return;
  uint32_t age = get_tmr10ms() - tango2LedHoldTick;
  if (tango2LedChecks == 0 && age >= 100) {
    tango2LedChecks = 1;
    tango2LedLogRegs("1 s after the hold");
  } else if (tango2LedChecks == 1 && age >= 500) {
    tango2LedChecks = 2;
    tango2LedLogRegs("5 s after the hold");
  }
}
#endif

void tango2LedApply()
{
  if (!tango2StatusSet) return;
  const bool crossfire = g_model.moduleData[INTERNAL_MODULE].type == MODULE_TYPE_CROSSFIRE;
  // The LED is ours in an alert (red, also with the Crossfire) and while the model's internal module is not
  // Crossfire (external RF or none: the blob has nothing to say). Otherwise it is the blob's (link state).
  // Called again from the service loop so that a model change takes the LED or gives it back.
  // The blob sets the LED timer up again ~0.5 s after boot and would undo an earlier hold: not before 0.8 s.
  bool ours = tango2LedAlert || (!crossfire && get_tmr10ms() >= 80);
  if (ours) {
    if (tango2LedHeld && tango2LedHeldRgb[0] == tango2StatusRgb[0] && tango2LedHeldRgb[1] == tango2StatusRgb[1] &&
        tango2LedHeldRgb[2] == tango2StatusRgb[2])
      return;
    tango2LedHold(tango2StatusRgb[0], tango2StatusRgb[1], tango2StatusRgb[2]);
    T2LOG("led: held %u,%u,%u", tango2StatusRgb[0], tango2StatusRgb[1], tango2StatusRgb[2]);
#if defined(TANGO2_LOG)
    tango2LedHoldTick = get_tmr10ms();
    tango2LedChecks = 0;
    tango2LedLogRegs("at hold");
#endif
  } else if (tango2LedRelease()) {
    T2LOG("led: released to the blob");
  }
}

// LED_ERROR_BEGIN()/LED_ERROR_END() (edgetx.h). Begin is called again at every pass of some alert
// loops; End is also called at the end of edgeTxInit() (the end of the boot phase).
void tango2LedAlertBegin()
{
  tango2LedAlert = true;
  statusLedSetPhase(STATUS_LED_PHASE_ERROR);
  tango2LedApply();
}

void tango2LedAlertEnd()
{
  tango2LedAlert = false;
  statusLedSetPhase(STATUS_LED_PHASE_READY);
  tango2LedApply();
}
#endif

void boardOff()
{
#if defined(LED_STRIP_GPIO) && !defined(BOOT) && !defined(RADIO_TANGO2)
  rgbLedStop();
  rgbLedClearAll();
#endif

#if !defined(RADIO_TANGO2) || defined(BOOT)
  // On the Tango 2 the OLED "backlight" is the panel itself. FreedomTX switches it off (BACKLIGHT_DISABLE, then
  // only the steady LED tells the user to release the key): done below with lcdOff(), after the sleep icon
  // has been drawn, once the blob is stopped.
  BACKLIGHT_DISABLE();
#endif

#if !defined(BOOT)
  T2LOG("boardOff: enter, button pressed %d", (int)pwrPressed());
  T2LOG_TIME("boardOff");
#endif

#if defined(RADIO_TANGO2) && !defined(BOOT)
  // Stop the Crossfire (config saved, RF off) BEFORE waiting for the power button release, as FreedomTX
  // does (boardOff in targets/tbs/board.cpp); stock EdgeTX has no such blob. While the button is still held
  // the LED shows the blob's steady "yellow" (state 3, (255,128,0) >> 2): it tells the user to release the
  // button, as on FreedomTX. It goes off after the release.
  crossfireShutdown();
  T2LOG("boardOff: crossfireShutdown done before the release wait");
  crossfireSuspend();
  tango2LedColour(63, 32, 0);
  T2LOG("boardOff: blob stopped, LED steady yellow until the release");
  lcdOff();   // the sleep icon goes away, only the LED tells the user to release the key
#endif

#if defined(PWR_BUTTON_PRESS)
#if !defined(BOOT)
  [[maybe_unused]] uint32_t releaseStart = get_tmr10ms();
#endif
  while (pwrPressed()) {
    WDG_RESET();
  }
#if !defined(BOOT)
  T2LOG("boardOff: button released after %lu ms", (unsigned long)((get_tmr10ms() - releaseStart) * 10));
#endif
#endif

#if defined(RADIO_TANGO2) && !defined(BOOT)
  tango2LedColour(0, 0, 0);
#endif

#if defined(RADIO_TANGO2) && !defined(BOOT)
  // Must run while the scheduler is alive so the blob task can handle the flag.
  T2LOG("boardOff: power cut next");
  T2LOG_TIME("power cut");
#if defined(TANGO2_LOG)
  if (!sdMounted()) sdInit();   // edgeTxClose() unmounted the card: mount it again just to write the log
#endif
  T2LOG_FILE("/CROSSFIRE/EEPROM.bin");
  tango2LogFlush(true);   // last chance before SysTick stops
#endif

  lcdOff();
  SysTick->CTRL = 0;

  // USB powers the MCU: do a software reset and wait in powerOffCharging()
#if defined(PWR_BUTTON_PRESS) && !defined(BOOT)
  if (usbPlugged()) {
    bkpWrite(BKREG_CHARGE_IDX, CHARGE_MAGIC);
    NVIC_SystemReset();
  }
#endif

  pwrOff();

  __disable_irq();

  while (1) {
    WDG_RESET();
#if defined(PWR_BUTTON_PRESS)
    if (!pwrPressed()) {
      PWR->CR |= PWR_CR_CWUF;
      PWR->CR |= PWR_CR_PDDS;
      SCB->SCR |= SCB_SCR_SLEEPDEEP_Msk;
      __WFE();
    }
#endif
  }
}
