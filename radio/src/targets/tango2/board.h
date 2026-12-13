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

#pragma once

#include <inttypes.h>
#include "hal.h"
#include "hal/serial_port.h"
#include "hal/watchdog_driver.h"

#include "definitions.h"
#include "edgetx_constants.h"
#include "board_common.h"

#if defined(ROTARY_ENCODER_NAVIGATION)
void rotaryEncoderInit();
void rotaryEncoderCheck();
#endif

// Flash layout.
// STM32F407xG = 1MB flash. EdgeTX uses the lower 768KB (0x08000000–0x080BFFFF);
// upper 256KB (0x080C0000–0x080FFFFF) is reserved for the TBS crossfire blob.
// TBS bootloader occupies the first 48KB (0xC000); firmware starts at 0x0800C000.
#define FLASHSIZE                       0xC0000  // 768KB (EdgeTX region, excl. crossfire blob)
#define FLASH_PAGESIZE                  256
#define BOOTLOADER_SIZE                 0xC000   // 48KB TBS bootloader
#define FIRMWARE_ADDRESS                0x08000000
#define FIRMWARE_LEN(fsize)             (fsize - BOOTLOADER_SIZE)
#define FIRMWARE_MAX_LEN                (FLASHSIZE - BOOTLOADER_SIZE)
#define APP_START_ADDRESS               (uint32_t)(FIRMWARE_ADDRESS + BOOTLOADER_SIZE)

#define LUA_MEM_MAX                     (0)    // unlimited

// Keys held during power-on to enter bootloader (ENTER+EXIT on X7 family)
#define BOOTLOADER_KEYS                 0x42

extern uint16_t sessionTimer;

// Board driver
void boardInit();
void boardOff();

#define HAS_HARDWARE_OPTIONS

PACK(typedef struct {
  uint8_t pcbrev:4;
  uint8_t sticksPwmDisabled:1;
  uint8_t pxx2Enabled:1;
}) HardwareOptions;

extern HardwareOptions hardwareOptions;

// Module power macros.
// PC.0 (CROSSFIRE_STATE / INTMODULE_PWR_GPIO) is initialised LOW by
// pwr_driver.cpp before the blob starts.  After crossfireTaskStart() the blob
// drives PC.0 itself to signal RF state; EdgeTX must not fight it.  RF is
// controlled via CRSF_FLAG_RF_OFF in shared memory (see crossfireShutdown()).
// The internal module port is virtual (CrossfireSharedSerialDriver): EdgeTX's
// CRSF frames go to the blob's crsf_rx FIFO. RF power/state stays blob-managed.
// Status LED (STATUS_LEDS): EdgeTX's colour logic on the blob's WS2812, see board.cpp
void ledRed();
void ledGreen();
void ledBlue();
void ledOff();
void ledBoot();
void tango2LedApply();
#if defined(TANGO2_LOG)
void tango2LedLogRegs(const char* when);   // log what the LED hold looks like in the registers
void tango2LedLogCheck();                  // 1 s and 5 s after a hold (menus loop)
#endif
bool tango2LedIsHeld();   // status LED held by us (blob frames cut); for the log

#if defined(INTERNAL_MODULE_CRSF) && !defined(BOOT) && !defined(SIMU)
// As FreedomTX: the blob's RF follows the model's internal module (CRSF_FLAG_RF_OFF).
#  ifdef __cplusplus
extern "C" void crossfireSetRfOff(bool off);
#  else
void crossfireSetRfOff(bool off);
#  endif
#  define INTERNAL_MODULE_ON()          crossfireSetRfOff(false)
#  define INTERNAL_MODULE_OFF()         crossfireSetRfOff(true)
#else
#  define INTERNAL_MODULE_ON()          do {} while(0)
#  define INTERNAL_MODULE_OFF()         do {} while(0)
#endif
#define EXTERNAL_MODULE_ON()            EXTERNAL_MODULE_PWR_ON()
#define EXTERNAL_MODULE_OFF()           EXTERNAL_MODULE_PWR_OFF()

// Trainer
#define SLAVE_MODE()                    (g_model.trainerData.mode == TRAINER_MODE_SLAVE)

// No physical function switches on the Tango 2
#define NUM_FUNCTIONS_SWITCHES          0
#define NUM_TRIMS                       4
#define NUM_TRIMS_KEYS                  (NUM_TRIMS * 2)

// Power driver
#define SOFT_PWR_CTRL
#if defined(PWR_BUTTON_PRESS)
#  define STARTUP_ANIMATION
#endif

#if defined(__cplusplus) && !defined(SIMU)
extern "C" {
#endif

void pwrInit();
uint32_t pwrCheck();
void pwrOn();
void pwrOff();
bool pwrPressed();
bool pwrOffPressed();
void pwrResetHandler();
#define pwrForcePressed()               false

#if defined(__cplusplus) && !defined(SIMU)
}
#endif

// Battery: 1S LiPo (Tango 2 internal single-cell pack)
// Thresholds from FreedomTX board.h (source of truth).
#define BATTERY_WARN                    34   // 3.4V
#define BATTERY_CRITICAL                33   // 3.3V
#define BATTERY_MIN                     33   // 3.3V
#define BATTERY_MAX                     42   // 4.2V
#define BATTERY_TYPE_FIXED

// Voltage divider: V_adc = V_batt * 2/3 (from FreedomTX BATT_SCALE comment).
// BATTERY_DIVIDER derived from: voltage_100mV = 1000*adc_filtered/BATTERY_DIVIDER
// with adc_filtered = adc_raw/2, Vref=3.07V, pd=2/3 → BATTERY_DIVIDER ≈ 44500.
// Calibrate via EdgeTX menu → Radio Setup → Battery Calibration.
// Board revision, from the HW_ID the TBS bootloader leaves in backup SRAM (BKREG_HW_ID_RADIO, low byte).
enum {
  PCBREV_Tango2_Unknown = 0,
  PCBREV_Tango2_V1,
  PCBREV_Tango2_V2,
  PCBREV_Tango2_V3,
};
#define IS_PCBREV_01()                  (hardwareOptions.pcbrev == PCBREV_Tango2_V1)
#define IS_PCBREV_02()                  (hardwareOptions.pcbrev == PCBREV_Tango2_V2)
#define IS_PCBREV_03()                  (hardwareOptions.pcbrev == PCBREV_Tango2_V3)

// FreedomTX BATT_SCALE 4.446 (V1) and BATT_SCALE2 4.162 (V2/V3), times 1000. (TBS's EdgeTX fork uses
// 4326 for V2/V3 instead of 4.162.) An unknown revision keeps the V1 value.
#define BATTERY_DIVIDER                 ((IS_PCBREV_02() || IS_PCBREV_03()) ? 4162 : 4446)
#define VOLTAGE_DROP                    0

// Backlight
// The Tango 2 LCD is an OLED (OLED_SCREEN in hw_defs/tango2.json): as on the other OLED radios,
// "brightness" is the panel contrast (Radio Setup > Brightness, g_eeGeneral.contrast), the backlight mode
// and duration mean when the display is on. Unlike them, "off" switches the panel off (lcdOff) instead of
// setting the contrast to 0, which protects it from image retention.
#define BACKLIGHT_DISABLE()             backlightDisable()
#define BACKLIGHT_FORCED_ON             255

void backlightInit();
void backlightDisable();
void backlightFullOn();
bool isBacklightEnabled();
void backlightEnable(uint8_t level);
#define BACKLIGHT_ENABLE()              backlightEnable(currentBacklightBright)

// LCD
#define IS_LCD_RESET_NEEDED()           true
#define LCD_CONTRAST_MIN                10
#define LCD_CONTRAST_MAX                30
#define LCD_CONTRAST_DEFAULT            20

void lcdInit();
void lcdInitFinish();
void lcdOff();
void lcdOn();

#if defined(LCD_DMA) && !defined(SIMU)
void lcdRefreshWait();
#if defined(TANGO2_LOG) && !defined(BOOT)
void lcdLogStats();   // one log line with the cost of lcdRefresh() since the last call, then resets it (menus task)
#endif
#else
#define lcdRefreshWait()
#endif

#if defined(SIMU) || !defined(__cplusplus)
void lcdRefresh();
#else
void lcdRefresh(bool wait = true);
#endif

void lcdSetRefVolt(unsigned char val);
#if LCD_W == 128
void lcdSetInvert(bool invert);
#endif
#ifdef __cplusplus
void lcdSetContrast(bool useDefault = false);
#endif
void lcdFlushed();

// Audio
void audioInit();

// Haptic
void hapticInit();
void hapticOff();
#if defined(HAPTIC_PWM)
  void hapticOn(uint32_t pwmPercent);
#else
  void hapticOn();
#endif

// USB Charger
#if defined(USB_CHARGER)
void usbChargerInit();
bool usbChargerLed();
#endif

// FIFO sizes
#define TELEMETRY_FIFO_SIZE             128
#define INTMODULE_FIFO_SIZE             128

// Debug / Lua serial
#define DEBUG_BAUDRATE                  115200
#define LUA_DEFAULT_BAUDRATE            115200

const etx_serial_port_t* auxSerialGetPort(int port_nr);

// Debug
void debugPutc(const char c);
