/*
 * Copyright (C) EdgeTX
 *
 * Based on code named
 *   opentx - https://github.com/opentx/opentx
 *   FreedomTX (TBS) - https://github.com/tbs-fpv/freedomtx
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

#include "hal/gpio.h"
#include "stm32_gpio.h"
#include "stm32_spi.h"

#include "stm32_dma.h"
#include <string.h>
#include "board.h"
#include "tango2_log.h"
#include "debug.h"
#include "lcd.h"

#include "hal/abnormal_reboot.h"
#include "timers_driver.h"

#if !defined(BOOT)
  #include "edgetx.h"
#endif

// TBS Tango 2 display: 128x96 4-bit grey OLED (SSD1327-class), 4-wire SPI on SPI3.
// FreedomTX drives it with the init sequence below (targets/tbs/lcd_driver_spi.cpp).
//
// EdgeTX draws on a 128x96 4-bit buffer (LCD_W x LCD_H, 2 pixels per byte, even x in the
// high nibble, colour 0 = full intensity), the same size and format as the panel. refresh()
// sends it rotated by 180 degrees (the panel showed the picture upside down): the rotation
// is done on the fly into lcdTx, which is sent by DMA (DMA cannot read the CCM RAM where our
// .bss lives, so the staging buffer sits in main SRAM).

#define PANEL_H                        96
#define PANEL_ROW_OFFSET               ((PANEL_H - LCD_H) / 2)

#define LCD_NCS_HIGH()  gpio_set(LCD_NCS_GPIO)
#define LCD_NCS_LOW()   gpio_clear(LCD_NCS_GPIO)
#define LCD_A0_HIGH()   gpio_set(LCD_A0_GPIO)
#define LCD_A0_LOW()    gpio_clear(LCD_A0_GPIO)
#define LCD_RST_HIGH()  gpio_set(LCD_RST_GPIO)
#define LCD_RST_LOW()   gpio_clear(LCD_RST_GPIO)

#define SPI_TIMEOUT     1000000UL

bool lcdInitFinished = false;
volatile bool lcd_busy = false;     // true while the DMA is sending a frame
// Frame sent by DMA: the 4 bpp conversion of displayBuf. Must be in main SRAM
// (__DMA): the DMA cannot read the CCM RAM where our .data/.bss live.
static uint8_t lcdTx[(LCD_W / 2) * LCD_H] __DMA;

static void lcdWaitDma()
{
  uint32_t t = 2000000UL;
  while (lcd_busy && --t) {}
  if (lcd_busy) {                   // transfer lost: recover instead of hanging
    LCD_DMA_Stream->CR &= ~DMA_SxCR_EN;
    LCD_SPI->CR2 &= ~SPI_CR2_TXDMAEN;
    LCD_NCS_HIGH();
    lcd_busy = false;
  }
}
static bool lcd_on = false;
static bool lcd_inverted = false;

static void spiSend(uint8_t byte)
{
  uint32_t t = SPI_TIMEOUT;
  while (!(LCD_SPI->SR & SPI_SR_TXE) && --t) {}
  LCD_SPI->DR = byte;
  t = SPI_TIMEOUT;
  while (!(LCD_SPI->SR & SPI_SR_RXNE) && --t) {}
  (void)LCD_SPI->DR;                // clear RXNE
}

void lcdWriteCommand(uint8_t byte)
{
  lcdWaitDma();
  LCD_A0_LOW();
  LCD_NCS_LOW();
  spiSend(byte);
  LCD_NCS_HIGH();
}

static void lcdWriteArg(uint8_t arg)
{
  lcdWaitDma();
  LCD_A0_LOW();
  LCD_NCS_LOW();
  spiSend(arg);
  LCD_NCS_HIGH();
}

static void lcdCommandArg(uint8_t cmd, uint8_t arg)
{
  lcdWriteCommand(cmd);
  lcdWriteArg(arg);
}

void lcdHardwareInit()
{
  stm32_spi_enable_clock(LCD_SPI);
  gpio_init_af(LCD_MOSI_GPIO, LCD_GPIO_AF, GPIO_PIN_SPEED_HIGH);
  gpio_init_af(LCD_CLK_GPIO, LCD_GPIO_AF, GPIO_PIN_SPEED_HIGH);

  // APB1 / 4 = 10.5 MHz (as FreedomTX)
  LCD_SPI->CR1 = 0;
  LCD_SPI->CR1 = SPI_CR1_SSM | SPI_CR1_SSI | SPI_CR1_CPOL | SPI_CR1_CPHA | SPI_CR1_BR_0;
  LCD_SPI->CR2 = 0;
  LCD_SPI->CR1 |= SPI_CR1_MSTR;
  LCD_SPI->CR1 |= SPI_CR1_SPE;

  // TX DMA: memory -> SPI data register, 8 bit, channel 0 (SPI3_TX = DMA1 stream 7)
  stm32_dma_enable_clock(LCD_DMA);
  LCD_DMA_Stream->CR &= ~DMA_SxCR_EN;
  while (LCD_DMA_Stream->CR & DMA_SxCR_EN) {}
  LCD_DMA->HIFCR = LCD_DMA_FLAGS;
  LCD_DMA_Stream->CR = DMA_SxCR_PL_0 | DMA_SxCR_MINC | DMA_SxCR_DIR_0;
  LCD_DMA_Stream->PAR = (uint32_t)&LCD_SPI->DR;
  LCD_DMA_Stream->FCR = 0x05;       // DMDIS | FTH_0, as the other EdgeTX SPI LCD drivers
  NVIC_SetPriority(LCD_DMA_Stream_IRQn, 7);
  NVIC_EnableIRQ(LCD_DMA_Stream_IRQn);

  gpio_init(LCD_NCS_GPIO, GPIO_OUT, GPIO_PIN_SPEED_MEDIUM);
  LCD_NCS_HIGH();
  gpio_init(LCD_RST_GPIO, GPIO_OUT, GPIO_PIN_SPEED_MEDIUM);
  gpio_init(LCD_A0_GPIO, GPIO_OUT, GPIO_PIN_SPEED_HIGH);
}

static void lcdPanelInit()
{
  lcdCommandArg(0xFD, 0x12);   // unlock
  lcdWriteCommand(0xAE);       // display off
  lcdCommandArg(0xA8, 0x7F);   // multiplex ratio
  lcdCommandArg(0xA1, 0x00);   // display start line
  lcdCommandArg(0xA2, 0x00);   // display offset
  lcdCommandArg(0xA0, 0x51);   // remap configuration
  lcdCommandArg(0xAB, 0x01);   // internal VDD regulator
  lcdCommandArg(0x81, 0x80);   // contrast
  lcdCommandArg(0xB1, 0x51);   // phase length
  lcdCommandArg(0xB3, 0x01);   // clock divider / oscillator
  lcdWriteCommand(0xB9);       // linear grey table
  lcdCommandArg(0xBC, 0x08);   // pre-charge voltage
  lcdCommandArg(0xBE, 0x07);   // VCOMH
  lcdCommandArg(0xB6, 0x01);   // second pre-charge
  lcdCommandArg(0xD5, 0x62);   // second pre-charge enable
  lcdWriteCommand(0xA4);       // normal display mode
}

void lcdRefreshWait()
{
  lcdWaitDma();
}

#if defined(TANGO2_LOG) && !defined(BOOT)
// Cost of lcdRefresh() for the log. Every refresh sends the whole frame (no comparison with the previous one,
// as stock): this tells how much time that takes. Cycle counts, 168 MHz; lcdLogStats() converts to us.
static uint32_t statN, statWaitSum, statWaitMax, statConvSum, statConvMax, statTotalSum, statTotalMax;
static uint32_t statSince;   // cycle counter at the last lcdLogStats()

static inline void statAdd(uint32_t& sum, uint32_t& max, uint32_t v)
{
  sum += v;
  if (v > max) max = v;
}

void lcdLogStats()
{
  const uint32_t now = tango2Cycles();
  const uint32_t periodUs = (now - statSince) / T2_CYCLES_PER_US;
  statSince = now;
  if (!statN) {
    T2LOG("  lcd: no refresh in this period");
    return;
  }
  const uint32_t permille = periodUs ? (uint32_t)(((uint64_t)statTotalSum / T2_CYCLES_PER_US) * 1000u / periodUs) : 0;
  // two lines: the log keeps 126 characters per line
  T2LOG("  lcd: %lu refreshes in %lu ms (%lu bytes sent), wait for the previous DMA avg/max %lu/%lu us",
        (unsigned long)statN, (unsigned long)(periodUs / 1000u), (unsigned long)(statN * sizeof(lcdTx)),
        (unsigned long)(statWaitSum / statN / T2_CYCLES_PER_US), (unsigned long)(statWaitMax / T2_CYCLES_PER_US));
  T2LOG("  lcd: convert avg/max %lu/%lu us, whole lcdRefresh avg/max %lu/%lu us = %lu.%lu%% of the time",
        (unsigned long)(statConvSum / statN / T2_CYCLES_PER_US), (unsigned long)(statConvMax / T2_CYCLES_PER_US),
        (unsigned long)(statTotalSum / statN / T2_CYCLES_PER_US), (unsigned long)(statTotalMax / T2_CYCLES_PER_US),
        (unsigned long)(permille / 10u), (unsigned long)(permille % 10u));
  statN = statWaitSum = statWaitMax = statConvSum = statConvMax = statTotalSum = statTotalMax = 0;
}
#endif

void lcdRefresh(bool wait)
{
  if (!lcdInitFinished) lcdInitFinish();
  if (!lcd_on) return;

#if defined(TANGO2_LOG) && !defined(BOOT)
  const uint32_t c0 = tango2Cycles();
#endif
  // the previous frame must be gone before lcdTx is overwritten
  lcdWaitDma();
#if defined(TANGO2_LOG) && !defined(BOOT)
  const uint32_t c1 = tango2Cycles();
#endif

  // rotate by 180 degrees: output (x, y) = input (W-1-x, H-1-y). Two pixels share a byte,
  // so the byte is mirrored and its nibbles swapped.
  uint8_t* out = lcdTx;
  for (unsigned y = 0; y < LCD_H; y++) {
    const uint8_t* in = displayBuf + (LCD_H - 1 - y) * (LCD_W / 2);
    for (unsigned k = 0; k < LCD_W / 2; k++) {
      const uint8_t b = in[LCD_W / 2 - 1 - k];
      *out++ = (uint8_t)((b << 4) | (b >> 4));
    }
  }

#if defined(TANGO2_LOG) && !defined(BOOT)
  const uint32_t c2 = tango2Cycles();
#endif

  // row window and column window (columns count in bytes = 2 pixels)
  lcdWriteCommand(0x75);
  lcdWriteArg(PANEL_ROW_OFFSET);
  lcdWriteArg(PANEL_ROW_OFFSET + LCD_H - 1);
  lcdWriteCommand(0x15);
  lcdWriteArg(0);
  lcdWriteArg(LCD_W / 2 - 1);

  LCD_A0_HIGH();
  LCD_NCS_LOW();

  lcd_busy = true;
  LCD_DMA_Stream->CR &= ~DMA_SxCR_EN;
  while (LCD_DMA_Stream->CR & DMA_SxCR_EN) {}
  LCD_DMA->HIFCR = LCD_DMA_FLAGS;
  LCD_DMA_Stream->M0AR = (uint32_t)lcdTx;
  LCD_DMA_Stream->NDTR = sizeof(lcdTx);
  LCD_DMA_Stream->CR |= DMA_SxCR_EN | DMA_SxCR_TCIE;
  LCD_SPI->CR2 |= SPI_CR2_TXDMAEN;

  if (wait) lcdWaitDma();

#if defined(TANGO2_LOG) && !defined(BOOT)
  const uint32_t c3 = tango2Cycles();
  statN++;
  statAdd(statWaitSum, statWaitMax, c1 - c0);
  statAdd(statConvSum, statConvMax, c2 - c1);
  statAdd(statTotalSum, statTotalMax, c3 - c0);
#endif
}

extern "C" void LCD_DMA_Stream_IRQHandler()
{
  LCD_DMA_Stream->CR &= ~DMA_SxCR_TCIE;   // stop the interrupt
  LCD_DMA->HIFCR = LCD_DMA_FLAG_INT;      // clear the flag
  LCD_SPI->CR2 &= ~SPI_CR2_TXDMAEN;
  LCD_DMA_Stream->CR &= ~DMA_SxCR_EN;

  // the DMA end interrupt comes two bytes before the end of the SPI transmission
  while (LCD_SPI->SR & SPI_SR_BSY) {}
  (void)LCD_SPI->DR;
  (void)LCD_SPI->SR;                      // clear a possible overrun flag
  LCD_NCS_HIGH();
  lcd_busy = false;
}

// Hard fault handler: the DMA interrupt cannot run there. Drop any frame in flight before
// drawing the fault screen, and finish the new one by polling.
void lcdFaultAbort()
{
  LCD_DMA_Stream->CR &= ~DMA_SxCR_EN;
  LCD_SPI->CR2 &= ~SPI_CR2_TXDMAEN;
  while (LCD_SPI->SR & SPI_SR_BSY) {}
  LCD_NCS_HIGH();
  lcd_busy = false;
}

void lcdFaultFlush()
{
  while (LCD_DMA_Stream->NDTR) {}
  while (LCD_SPI->SR & SPI_SR_BSY) {}
  LCD_NCS_HIGH();
  lcd_busy = false;
}

void lcdOff()
{
  if (!lcd_on) return;
  lcdCommandArg(0xFD, 0x12);
  lcdWriteCommand(0xAE);            // sleep
  delay_ms(3);
  lcd_on = false;
}

void lcdOn()
{
  if (!lcdInitFinished) lcdInitFinish();   // panel init first; it ends by calling lcdOn() itself
  if (lcd_on) return;
  lcdCommandArg(0xFD, 0x12);
  lcdWriteCommand(0xAF);
  lcd_on = true;
}

bool isLcdOn() { return lcd_on; }

void lcdReset()
{
  LCD_NCS_HIGH();
  LCD_RST_HIGH();
  delay_ms(50);
  LCD_RST_LOW();
  delay_ms(50);
  LCD_RST_HIGH();
  delay_ms(50);
}

void lcdInit()
{
  lcdHardwareInit();
  lcdReset();
}

static void lcdClearPanelRam()
{
  lcdWriteCommand(0x75); lcdWriteArg(0); lcdWriteArg(PANEL_H - 1);
  lcdWriteCommand(0x15); lcdWriteArg(0); lcdWriteArg(LCD_W / 2 - 1);
  LCD_A0_HIGH();
  LCD_NCS_LOW();
  for (unsigned i = 0; i < PANEL_H * (LCD_W / 2); i++) {
    uint32_t t = SPI_TIMEOUT;
    while (!(LCD_SPI->SR & SPI_SR_TXE) && --t) {}
    LCD_SPI->DR = 0;
  }
  uint32_t t = SPI_TIMEOUT;
  while ((LCD_SPI->SR & SPI_SR_BSY) && --t) {}
  (void)LCD_SPI->DR;
  (void)LCD_SPI->SR;
  LCD_NCS_HIGH();
}

void lcdInitFinish()
{
  lcdInitFinished = true;
  lcdPanelInit();
  lcdClearPanelRam();
  lcdOn();
  delay_ms(20);
}

// Raw OLED contrast (0..255). Only sent when it changes: the backlight code calls this
// every 10 ms while the screen is on.
void lcdAdjustContrast(uint8_t val)
{
  static int16_t last = -1;
  if (!lcdInitFinished) lcdInitFinish();
  if (last == val) return;
  last = val;
  lcdCommandArg(0x81, val);
}

// "Contrast" of Radio Setup (LCD_CONTRAST_MIN..MAX = 10..30, default 20) drives the OLED
// contrast: 10 -> 0x18, 20 -> ~0x7C (the old fixed value), 30 -> 0xE0. The panel has no
// backlight, so there is no separate "Brightness" setting.
void lcdSetRefVolt(uint8_t val)
{
  if (val < LCD_CONTRAST_MIN) val = LCD_CONTRAST_MIN;
  if (val > LCD_CONTRAST_MAX) val = LCD_CONTRAST_MAX;
  lcdAdjustContrast(0x18 + (uint32_t)(val - LCD_CONTRAST_MIN) * (0xE0 - 0x18) /
                               (LCD_CONTRAST_MAX - LCD_CONTRAST_MIN));
}

void lcdSetInvert(bool invert)
{
  lcd_inverted = invert;
  if (!lcdInitFinished) lcdInitFinish();
  // SSD1327: 0xA4 normal, 0xA7 inverse. Not 0xA6: here it means "entire display OFF"
  // (all pixels GS0), unlike the SSD1306/ST7565 family where 0xA6 is "normal".
  lcdWriteCommand(invert ? 0xA7 : 0xA4);
}
