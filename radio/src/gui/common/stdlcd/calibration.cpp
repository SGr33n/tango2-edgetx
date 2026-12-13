/*
 * Copyright (C) EdgeTX
 *
 * Based on code named
 *   opentx - https://github.com/opentx/opentx
 *   th9x - http://code.google.com/p/th9x
 *   er9x - http://code.google.com/p/er9x
 *   gruvin9x - http://code.google.com/p/gruvin9x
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
 *   (changes 2026-11, see the git history)
 */

#include "edgetx.h"
#include "calibration.h"
#include "analogs.h"

#include "hal/adc_driver.h"

void menuCommonCalibOptions(event_t event)
{
  SIMPLE_SUBMENU(STR_AXISDIR, HEADER_LINE+4);
  uint8_t sub = menuVerticalPosition;

  coord_t y = MENU_HEADER_HEIGHT + 1;
  lcdDrawTextAlignedLeft(y, STR_STICKS);
  lcdDrawText(LCD_W / 3 * 2, y, STR_MENU_INVERT, CENTERED);
  y+=FH;
  for(uint8_t i = 0; i < 4; i++) {
    uint8_t k = i + menuVerticalOffset;
    LcdFlags attr = (sub == k) ? INVERS : 0;

    lcdDrawTextIndented(y, CHAR_STICK);
    lcdDrawText(lcdNextPos, y, analogGetCanonicalName(ADC_INPUT_MAIN, i), 0);
    bool stickInversion = getStickInversion(i);
    lcdDrawChar(LCD_W / 3 * 2, y, stickInversion ? 127 : 126, attr);
    if (attr) stickInversion = checkIncDec(event, stickInversion, 0, 1, EE_GENERAL);
    setStickInversion(i, stickInversion);
    y+=FH;
  }
}

#if defined(RADIO_CALIBRATION_HALL) && !defined(SIMU)

#include "crossfire_driver.h"

// Hall sticks of the Tango 2 (as FreedomTX radio_calibration_hall.cpp, same protocol with the
// blob): 1) choose the gimbal, 2) hold the stick at 9 points for 3 s each while the blob
// measures them, 3) the blob computes its correction, 4) the usual EdgeTX centre / min-max /
// store steps. MENU at the start skips the 9 points and does only the standard calibration.
enum { GIMBAL_LEFT_SEL = 0, GIMBAL_BOTH_SEL, GIMBAL_RIGHT_SEL };

#define CALIB_POINT_COUNT      (CALIB_SET_P8 - CALIB_SET_P0 + 1)
#define POINT_CAL_COUNTDOWN    (3)
// blob values of stick_state
#define BLOB_STICKS_RUNNING    (11)   // any value > 10 makes the blob output the sticks
#define BLOB_STICKS_STORE      (14)
#define BLOB_STICKS_IDLE       (15)

static const int16_t point_pos[CALIB_POINT_COUNT][2] = {
  {0, 0}, {1024, 0}, {1024, 1024}, {0, 1024}, {-1024, 1024},
  {-1024, 0}, {-1024, -1024}, {0, -1024}, {1024, -1024}};

static const char * const pointText[CALIB_POINT_COUNT] = {
  "HOLD STICK AT CENTER", "HOLD AT MIDDLE RIGHT", "HOLD AT TOP RIGHT",
  "HOLD AT TOP MIDDLE", "HOLD AT TOP LEFT", "HOLD AT MIDDLE LEFT",
  "HOLD AT BOTTOM LEFT", "HOLD AT BOTTOM MIDDLE", "HOLD AT BOTTOM RIGHT"};

void menuCommonCalib(event_t event)
{
  static uint8_t gimSelect = GIMBAL_BOTH_SEL;
  static int8_t count = POINT_CAL_COUNTDOWN;
  static uint16_t countdownSec = 0;
  static bool calcShown = false;
  int16_t forcePos[MAX_STICKS] = {0};
  bool forced = false;
  uint8_t & state = reusableBuffer.calib.state;

  // the blob finished computing and moved on by itself
  if (state == CALIB_CAL_POINTS && crossfireGetStickState() >= BLOB_STICKS_RUNNING)
    state = CALIB_SET_MIDPOINT;

  resetBacklightTimeout();
  menuCalibrationState = state;   // make sure we don't scroll while calibrating

  switch (event) {
    case EVT_ENTRY:
    case EVT_KEY_BREAK(KEY_EXIT):
      state = CALIB_START;
      crossfireSetStickState(BLOB_STICKS_IDLE);
      break;

    case EVT_KEY_LONG(KEY_ENTER):
      killEvents(event);
      pushMenu(menuCommonCalibOptions);
      break;

    case EVT_KEY_BREAK(KEY_ENTER):
      if (state != CALIB_CAL_POINTS)   // the blob advances from CAL_POINTS by itself
        state++;
      if (state >= CALIB_SET_P0 && state <= CALIB_SET_P8) {
        count = POINT_CAL_COUNTDOWN;
        countdownSec = get_tmr10ms() / 100;
      }
      break;

    case EVT_KEY_BREAK(KEY_MENU):
      if (state == CALIB_START) {
        state = CALIB_SET_MIDPOINT;                       // standard calibration only
      } else if (state >= CALIB_SET_P0 && state <= CALIB_CAL_POINTS) {
        state = CALIB_SET_P0;                             // measure the 9 points again
        count = POINT_CAL_COUNTDOWN;
        countdownSec = get_tmr10ms() / 100;
      }
      break;

    case EVT_ROTARY_RIGHT:
      if (state == CALIB_START && gimSelect < GIMBAL_RIGHT_SEL) gimSelect++;
      break;

    case EVT_ROTARY_LEFT:
      if (state == CALIB_START && gimSelect > GIMBAL_LEFT_SEL) gimSelect--;
      break;
  }

  if (state != CALIB_CAL_POINTS)
    calcShown = false;

  switch (state) {
    case CALIB_START:
      // START CALIBRATION
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+FH, STR_MENUTOSTART, CENTERED);
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+2*FH, "[MENU] standard only", CENTERED);
      lcdDrawText(15, MENU_HEADER_HEIGHT+4*FH, "LEFT", gimSelect == GIMBAL_LEFT_SEL ? INVERS : 0);
      lcdDrawText(53, MENU_HEADER_HEIGHT+4*FH, "BOTH", gimSelect == GIMBAL_BOTH_SEL ? INVERS : 0);
      lcdDrawText(90, MENU_HEADER_HEIGHT+4*FH, "RIGHT", gimSelect == GIMBAL_RIGHT_SEL ? INVERS : 0);
      crossfireSetGimSelect(gimSelect);
      count = POINT_CAL_COUNTDOWN;
      countdownSec = get_tmr10ms() / 100;
      break;

    case CALIB_SET_P0 ... CALIB_SET_P8: {
      const uint8_t p = state - CALIB_SET_P0;
      crossfireSetStickState(state);
      const int16_t lx = (gimSelect != GIMBAL_RIGHT_SEL) ? point_pos[p][0] : 0;
      const int16_t ly = (gimSelect != GIMBAL_RIGHT_SEL) ? point_pos[p][1] : 0;
      const int16_t rx = (gimSelect != GIMBAL_LEFT_SEL) ? point_pos[p][0] : 0;
      const int16_t ry = (gimSelect != GIMBAL_LEFT_SEL) ? point_pos[p][1] : 0;
      forcePos[ADC_MAIN_LH] = lx;
      forcePos[ADC_MAIN_LV] = ly;
      forcePos[ADC_MAIN_RV] = ry;
      forcePos[ADC_MAIN_RH] = rx;
      forced = true;
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+4*FH, pointText[p], INVERS|CENTERED);
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+2*FH, STR_MENUWHENDONE, CENTERED);
      // 3 s countdown (3, 2, 1 spoken), then the next point
      const uint16_t now = get_tmr10ms() / 100;
      if (count == -1) {
        AUDIO_KEY_PRESS();
        count = POINT_CAL_COUNTDOWN;
        countdownSec = now;
        state++;
      } else if (now - countdownSec >= 1) {
        if (count != 0) playNumber(count, 0, 0, 0);
        count--;
        countdownSec = now;
      }
      break;
    }

    case CALIB_CAL_POINTS:
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+4*FH, "CALCULATING CONSTANTS", INVERS|CENTERED);
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+2*FH, "RELEASE THE STICK", CENTERED);
      // The blob runs above the menus task and computes for ~15 s without releasing the CPU
      // (screen and mixer stand still): show this page first, start the computation on the
      // next call, once the frame has been sent.
      if (calcShown)
        crossfireSetStickState(CALIB_CAL_POINTS);
      calcShown = true;
      break;

    case CALIB_SET_MIDPOINT:
      crossfireSetStickState(BLOB_STICKS_RUNNING);
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+FH, STR_SETMIDPOINT, INVERS|CENTERED);
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+2*FH, STR_MENUWHENDONE, CENTERED);
      adcCalibSetMidPoint();
      break;

    case CALIB_MOVE_STICKS:
      crossfireSetStickState(BLOB_STICKS_RUNNING);
      // as FreedomTX: along the axes only (a "+"), no corners, or the end stops are read too high
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT, "MOVE IN \"+\" PATTERN", INVERS|CENTERED);
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+FH, "TO THE END STOPS", CENTERED);
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+2*FH, STR_MENUWHENDONE, CENTERED);
      adcCalibSetMinMax();
      break;

    case CALIB_STORE:
      // the blob frees its measuring buffers in this state; stays until the next page entry
      crossfireSetStickState(BLOB_STICKS_STORE);
      adcCalibStore();
      state = CALIB_FINISHED;
      break;

    default:
      state = CALIB_START;
      break;
  }

  doMainScreenGraphicsCalibration(forced ? forcePos : nullptr);
}

#else

void menuCommonCalib(event_t event)
{
  // make sure we don't scroll while calibrating
  menuCalibrationState = reusableBuffer.calib.state;

  switch (event) {
    case EVT_ENTRY:
    case EVT_KEY_BREAK(KEY_EXIT):
      reusableBuffer.calib.state = CALIB_START;
      break;

    case EVT_KEY_LONG(KEY_ENTER):
      killEvents(event);
      pushMenu(menuCommonCalibOptions);
      break;

    case EVT_KEY_BREAK(KEY_ENTER):
      reusableBuffer.calib.state++;
      break;
  }

  switch (reusableBuffer.calib.state) {
    case CALIB_START:
      // START CALIBRATION
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+2*FH, STR_MENUTOSTART, CENTERED);
      break;

    case CALIB_SET_MIDPOINT:
      // SET MIDPOINT
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+FH, STR_SETMIDPOINT, INVERS|CENTERED);
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+2*FH, STR_MENUWHENDONE, CENTERED);
      adcCalibSetMidPoint();
      break;

    case CALIB_MOVE_STICKS:
      // MOVE STICKS/POTS
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT, STR_MOVESTICKSPOTS, INVERS|CENTERED);
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+FH, STR_MENUAXISDIR, CENTERED);
      lcdDrawText(LCD_W/2, MENU_HEADER_HEIGHT+2*FH, STR_MENUWHENDONE, CENTERED);
      adcCalibSetMinMax();
      break;

    case CALIB_STORE:
      adcCalibStore();
      reusableBuffer.calib.state = CALIB_FINISHED;
      break;

    default:
      reusableBuffer.calib.state = CALIB_START;
      break;
  }

  doMainScreenGraphics();
}

#endif // RADIO_CALIBRATION_HALL
