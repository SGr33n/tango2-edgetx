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

const unsigned char splashdata[]  = {
  'S','P','S',0,
  #include "bitmaps/128x64/splash.lbm"
  'S','P','E',0 };

const unsigned char * const splash_lbm = splashdata+4;

void drawSplash()
{
  lcdClear();
  lcdDraw1bitBitmap(0, (LCD_H - 64) / 2, splash_lbm, 0, 0);   // the splash is a 128x64 picture
  lcdRefresh();
}

#if defined(RADIO_TANGO2) && !defined(BOOT)
// Shown when the Crossfire blob asks for an update/reboot into the TBS bootloader
// (CRSF_FLAG_SHOW_BOOTLOADER_ICON). Drawn with primitives: arrow pointing down onto a tray.
void drawDownload(bool crossfireUpdate)
{
  lcdClear();
  const coord_t cx = LCD_W / 2;
  const coord_t top = LCD_H / 2 - 30;
  lcdDrawSolidFilledRect(cx - 5, top, 11, 20, FORCE);
  for (coord_t i = 0; i < 14; i++) {
    lcdDrawSolidHorizontalLine(cx - (13 - i), top + 20 + i, 2 * (13 - i) + 1, FORCE);
  }
  lcdDrawSolidFilledRect(cx - 20, top + 38, 41, 4, FORCE);
  lcdDrawCenteredText(top + 48, "DOWNLOAD", 0);
  if (crossfireUpdate) {
    lcdDrawCenteredText(LCD_H - FH, "UPDATE CROSSFIRE", 0);
  }
  lcdRefresh();
  lcdRefreshWait();
}
#endif
