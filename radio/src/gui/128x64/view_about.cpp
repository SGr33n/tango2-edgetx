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
 *   (changes 2026-06 .. 2026-11, see the git history)
 */

#include "edgetx.h"
#include "stamp.h"

#define ABOUT_INDENT 4

#if defined(VERSION_TAG)
const char ABOUT_VERSION_1[] = "EdgeTX " "(" VERSION_TAG ")" "\036\"" CODENAME "\"";
#else
const char ABOUT_VERSION_1[] = "EdgeTX " "(" VERSION_PREFIX VERSION VERSION_SUFFIX ")";
#endif
const char ABOUT_VERSION_2[] = "Copyright (C) " BUILD_YEAR " EdgeTX";
const char ABOUT_VERSION_3[] = "https://edgetx.org";

void menuAboutView(event_t event)
{
  switch(event)
  {
    case EVT_KEY_BREAK(KEY_EXIT):
    case EVT_KEY_BREAK(KEY_ENTER):
      chainMenu(menuMainView);
      break;
  }

  lcdDrawText(1, 0, STR_ABOUTUS, DBLSIZE|INVERS);

  lcdDrawText(ABOUT_INDENT, 22, ABOUT_VERSION_1, SMLSIZE);
  lcdDrawText(ABOUT_INDENT, 38, ABOUT_VERSION_2, SMLSIZE);
  lcdDrawText(ABOUT_INDENT, 46, ABOUT_VERSION_3, SMLSIZE);
#if defined(RADIO_TANGO2)
  // credits of this port (unofficial, not made or endorsed by EdgeTX or TBS)
  lcdDrawText(ABOUT_INDENT, 62, "Tango 2 port (unofficial)", SMLSIZE);
  lcdDrawText(ABOUT_INDENT, 70, "Sergio de Falco", SMLSIZE);
  lcdDrawText(ABOUT_INDENT, 78, "sergiodefalco.com", SMLSIZE);
#endif
}
