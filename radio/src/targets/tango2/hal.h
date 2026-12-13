/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * Based on code from FreedomTX (TBS) - https://github.com/tbs-fpv/freedomtx
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * TBS Tango 2 hardware abstraction layer.
 *
 * Source of truth: freedomtx/radio/src/targets/tbs/hal.h (RADIO_TANGO section).
 * Pin assignments verified against FreedomTX. [TODO] markers indicate pins not
 * present in FreedomTX hal.h and still requiring PCB trace confirmation.
 */

#pragma once

#include "hal_settings.h"

// CPU and peripheral clock frequencies (CPU_FREQ, PERI1/2_FREQUENCY, TIMER_MULT_APB1/2) and the
// millisecond and mixer scheduler timers now come from the generated hal_settings.h
// (hw_defs/tango2.json, "timers"). STM32F407 at 168 MHz (PLL_M=4, PLL_N=168, P=2, HSE=8 MHz).

// ---------------------------------------------------------------------------
// Rotary encoder, haptic and USB pins now come from the generated hal_settings.h
// (hw_defs/tango2.json: "rotenc", "haptic", "usb").
// Rotary: PA.8 = A, PA.10 = B [VERIFIED vs freedomtx hal.h]; only A raises an interrupt, B is read
// from IDR on each A edge (no ROTARY_ENCODER_EXTI_LINE2: EXTI10..13 belong to the blob). TIM5 is not
// available either (the blob's time base): the debounce timer is TIM4. Haptic: PB.0 = TIM3_CH3 (AF2).
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// ADC
// Tango 2 sticks use Hall-effect sensors — NOT connected to the STM32 ADC.
// The only ADC input is VBAT on PB.1 / ADC1_IN9.
// Verified: freedomtx hal.h RADIO_TANGO ADC section has only ADC_GPIO_PIN_BATT.
// ---------------------------------------------------------------------------
#define ADC_VREF_PREC2                   307  // 3.07V, verified from FreedomTX

#define ADC_MAIN                         ADC1
#define ADC_DMA                          DMA2
#define ADC_DMA_STREAM                   LL_DMA_STREAM_4
#define ADC_DMA_CHANNEL                  LL_DMA_CHANNEL_0

// Battery voltage  [VERIFIED: PB.01 = ADC1_IN9 — freedomtx hal.h ADC_GPIO_PIN_BATT]
#define ADC_GPIO_PIN_BATT                GPIO_PIN(GPIOB, 1)
#define ADC_CHANNEL_BATT                 LL_ADC_CHANNEL_9

// ---------------------------------------------------------------------------
// Power  [VERIFIED: PB.14 = switch, PB.12 = keep-alive — freedomtx hal.h]
// ---------------------------------------------------------------------------
#define PWR_SWITCH_GPIO                  GPIO_PIN(GPIOB, 14) // PB.14
#define PWR_SWITCH_PIN_ACTIVE_HIGH                           // pressed = high (freedomtx hal.h:212)
#define PWR_ON_GPIO                      GPIO_PIN(GPIOB, 12) // PB.12

// ---------------------------------------------------------------------------
// Charger state  [VERIFIED: PD.10 = state, PD.11 = fault — freedomtx hal.h RADIO_TANGO]
// Active low: GPIO low = charging / fault.
// ---------------------------------------------------------------------------
#define CHARGER_STATE_GPIO               GPIO_PIN(GPIOD, 10) // PD.10
#define CHARGER_FAULT_GPIO               GPIO_PIN(GPIOD, 11) // PD.11

// EdgeTX usb_charger_driver.cpp expects USB_CHARGER_GPIO (active-low, init as input with pull-up).
// Map to CHARGER_STATE_GPIO (PD.10); active-low matches FreedomTX IS_CHARGING_STATE() == Bit_RESET.
#define USB_CHARGER_GPIO                 CHARGER_STATE_GPIO

// ---------------------------------------------------------------------------
// LED Strip — WS2812 RGB  [VERIFIED: PB.11 / TIM2_CH4 / DMA1_Stream6 — freedomtx hal.h LED section]
// ---------------------------------------------------------------------------
#ifndef RGBLEDS
  #define RGBLEDS
#endif
#define LED_STRIP_LENGTH                 1
#define BLING_LED_STRIP_START            0
#define BLING_LED_STRIP_LENGTH           1
#define LED_STRIP_GPIO                   GPIO_PIN(GPIOB, 11) // PB.11 / TIM2_CH4
#define LED_STRIP_GPIO_AF                LL_GPIO_AF_1        // TIM2
#define LED_STRIP_TIMER                  TIM2
#define LED_STRIP_TIMER_FREQ             (PERI1_FREQUENCY * TIMER_MULT_APB1)
#define LED_STRIP_TIMER_CHANNEL          LL_TIM_CHANNEL_CH4
#define LED_STRIP_TIMER_DMA              DMA1
#define LED_STRIP_TIMER_DMA_CHANNEL      LL_DMA_CHANNEL_3
#define LED_STRIP_TIMER_DMA_STREAM       LL_DMA_STREAM_6
#define LED_STRIP_TIMER_DMA_IRQn         DMA1_Stream6_IRQn
#define LED_STRIP_TIMER_DMA_IRQHandler   DMA1_Stream6_IRQHandler
#define LED_STRIP_REFRESH_PERIOD         50 // ms

// ---------------------------------------------------------------------------
// Internal Module — CRSF (TBS Crossfire co-processor)
// The crossfire RF co-processor is driven entirely via CrossfireSharedData in
// CCM RAM. INTMODULE_PWR_GPIO (PC.0 = CROSSFIRE_STATE) enables RF when high;
// it is driven by INTERNAL_MODULE_ON/OFF() and initialised low at boot.
// INTMODULE_BOOTCMD_GPIO is the same pin: setting it low at boot is correct.
// There is no host UART to the co-processor: the internal module "serial port"
// is virtual and backed by the crsf_tx / crsf_rx FIFOs in shared memory
// (CrossfireSharedSerialDriver in crossfire_driver.cpp).
// ---------------------------------------------------------------------------
#define INTMODULE_PWR_GPIO               GPIO_PIN(GPIOC, 0)  // PC.0 = CROSSFIRE_STATE
#define INTMODULE_VIRTUAL_SERIAL
#define INTMODULE_BOOTCMD_GPIO           GPIO_PIN(GPIOC, 0)  // PC.0 = CROSSFIRE_STATE
#define INTMODULE_BOOTCMD_DEFAULT        0

// ---------------------------------------------------------------------------
// External Module  [VERIFIED: PE.5 = PWR, PC.6/PC.7 = USART6, TIM8, DMA2]
// freedomtx hal.h EXTMODULE_* section (RADIO_TANGO).
// ---------------------------------------------------------------------------
#define EXTMODULE_PWR_GPIO               GPIO_PIN(GPIOE, 5)  // PE.05
#define EXTERNAL_MODULE_PWR_ON()         gpio_set(EXTMODULE_PWR_GPIO)
#define EXTERNAL_MODULE_PWR_OFF()        gpio_clear(EXTMODULE_PWR_GPIO)
#define IS_EXTERNAL_MODULE_ON()          gpio_read(EXTMODULE_PWR_GPIO)
#define EXTMODULE_TX_GPIO                GPIO_PIN(GPIOC, 6)  // PC.06 / USART6_TX
#define EXTMODULE_RX_GPIO                GPIO_PIN(GPIOC, 7)  // PC.07 / USART6_RX
#define EXTMODULE_TIMER                  TIM8
#define EXTMODULE_TIMER_Channel          LL_TIM_CHANNEL_CH1
#define EXTMODULE_TIMER_FREQ             (PERI2_FREQUENCY * TIMER_MULT_APB2)
#define EXTMODULE_TIMER_IRQn             TIM8_UP_TIM13_IRQn
// crossfire_driver.cpp owns the real TIM8_UP_TIM13_IRQHandler (composite handler).
// module_ports.cpp's EXTMODULE_TIMER_IRQHandler is renamed to this stub so the
// linker no longer sees two definitions of TIM8_UP_TIM13_IRQHandler.
#define EXTMODULE_TIMER_IRQHandler       _tango2_extmodule_tim8_update_isr
#define EXTMODULE_TIMER_TX_GPIO_AF       LL_GPIO_AF_3        // TIM8_CH1
#define EXTMODULE_TIMER_DMA_CHANNEL      LL_DMA_CHANNEL_7
#define EXTMODULE_TIMER_DMA              DMA2
#define EXTMODULE_TIMER_DMA_STREAM       LL_DMA_STREAM_1
#define EXTMODULE_TIMER_DMA_STREAM_IRQn  DMA2_Stream1_IRQn
#define EXTMODULE_TIMER_DMA_IRQHandler   DMA2_Stream1_IRQHandler
#define EXTMODULE_USART                  USART6
#define EXTMODULE_USART_IRQn             USART6_IRQn
#define EXTMODULE_USART_IRQHandler       USART6_IRQHandler
#define EXTMODULE_USART_TX_DMA           DMA2
#define EXTMODULE_USART_TX_DMA_CHANNEL   LL_DMA_CHANNEL_5
#define EXTMODULE_USART_TX_DMA_STREAM    LL_DMA_STREAM_6
#define EXTMODULE_USART_RX_DMA_CHANNEL   LL_DMA_CHANNEL_5
#define EXTMODULE_USART_RX_DMA_STREAM    LL_DMA_STREAM_1

// ---------------------------------------------------------------------------
// Crossfire DIO interrupts  [VERIFIED by disassembly of blob v6.48]
// The blob configures four rising-edge inputs itself (HAL-style pin table at
// 0x080DDC2C): PE.10, PE.11, PE.12, PE.13 -> EXTI10..13, SYSCFG_EXTICR3/4 = PE.
// Nothing here needs to know the lines: crossfire_driver.cpp owns
// EXTI15_10_IRQHandler and forwards to the blob's trampoline.  Lines 10..13
// are therefore reserved for the blob (no other EXTI10..13 users on this board).
// ---------------------------------------------------------------------------
// Telemetry  [VERIFIED: PD.8/PD.9 = USART3, PE.4 = DIR — freedomtx hal.h RADIO_TANGO]
// EXTI reuses the EXTI9_5 IRQ already used by the rotary encoder (PA.8).
// This requires TELEMETRY_EXTI_REUSE_INTERRUPT_ROTARY_ENCODER.
// ---------------------------------------------------------------------------
#define TELEMETRY_EXTI_REUSE_INTERRUPT_ROTARY_ENCODER  // freedomtx hal.h RADIO_TANGO
#define TELEMETRY_DIR_GPIO               GPIO_PIN(GPIOE, 4)  // PE.04
#define TELEMETRY_SET_INPUT              0
#define TELEMETRY_TX_GPIO                GPIO_PIN(GPIOD, 8)  // PD.08 / USART3_TX
#define TELEMETRY_RX_GPIO                GPIO_PIN(GPIOD, 9)  // PD.09 / USART3_RX
#define TELEMETRY_USART                  USART3
#define TELEMETRY_DMA                    DMA1
#define TELEMETRY_DMA_Stream_TX          LL_DMA_STREAM_3
#define TELEMETRY_DMA_Channel_TX         LL_DMA_CHANNEL_4
#define TELEMETRY_DMA_TX_Stream_IRQ      DMA1_Stream3_IRQn
#define TELEMETRY_DMA_TX_IRQHandler      DMA1_Stream3_IRQHandler
#define TELEMETRY_DMA_TX_FLAG_TC         DMA_IT_TCIF3
#define TELEMETRY_USART_IRQHandler       USART3_IRQHandler
#define TELEMETRY_USART_IRQn             USART3_IRQn
// EXTI9_5 is shared with rotary encoder; telemetry uses PD.9 rising edge.
#define TELEMETRY_EXTI_PORT              LL_SYSCFG_EXTI_PORTD
#define TELEMETRY_EXTI_SYS_LINE          LL_SYSCFG_EXTI_LINE9
#define TELEMETRY_EXTI_LINE              LL_EXTI_LINE_9
#define TELEMETRY_EXTI_TRIGGER           LL_EXTI_TRIGGER_RISING

#define TELEMETRY_TIMER                  TIM11
#define TELEMETRY_TIMER_IRQn             TIM1_TRG_COM_TIM11_IRQn
#define TELEMETRY_TIMER_IRQHandler       TIM1_TRG_COM_TIM11_IRQHandler

// EXTI4 for telemetry RX frame detection
#define TELEMETRY_RX_FRAME_EXTI_LINE     LL_EXTI_LINE_4
#define USE_EXTI4_IRQ
#define EXTI4_IRQ_Priority               5


// ---------------------------------------------------------------------------
// Backlight
// The Tango 2 has NO dedicated backlight hardware (verified: FreedomTX
// defines BACKLIGHT_RCC_AHB1Periph 0 / BACKLIGHT_RCC_APB1Periph 0 for
// RADIO_TANGO). backlightDisable() = lcdOff(); backlightEnable() = contrast.
// Do NOT define BACKLIGHT_GPIO — the no-op branch in backlight_driver.cpp
// will be selected automatically.
// ---------------------------------------------------------------------------
#define BACKLIGHT_TIMEOUT_MIN            2
// BACKLIGHT_FORCED_ON is defined in board.h (255 for an OLED screen, as stock taranis)
#define BACKLIGHT_LEVEL_MAX              100

// ---------------------------------------------------------------------------
// LCD — SPI3, DMA1_Stream7  [VERIFIED: all pins from freedomtx hal.h LCD section]
// SPI3: PB.3 = CLK, PB.5 = MOSI (AF6 = SPI3)
// Control: PD.1 = NCS, PD.3 = RST, PD.6 = DC/A0
// ---------------------------------------------------------------------------
#ifndef LCD_VERTICAL_INVERT
  #define LCD_VERTICAL_INVERT            // verified from FreedomTX CMakeLists
#endif
#ifndef LCD_HORIZONTAL_INVERT
  #define LCD_HORIZONTAL_INVERT          // verified from FreedomTX CMakeLists
#endif

#define LCD_MOSI_GPIO                    GPIO_PIN(GPIOB, 5)  // PB.05 / SPI3_MOSI
#define LCD_CLK_GPIO                     GPIO_PIN(GPIOB, 3)  // PB.03 / SPI3_SCK
#define LCD_A0_GPIO                      GPIO_PIN(GPIOD, 6)  // PD.06 (DC)
#define LCD_NCS_GPIO                     GPIO_PIN(GPIOD, 1)  // PD.01
#define LCD_RST_GPIO                     GPIO_PIN(GPIOD, 3)  // PD.03
#define LCD_DMA                          DMA1
#define LCD_DMA_Stream                   DMA1_Stream7
#define LCD_DMA_Stream_IRQn              DMA1_Stream7_IRQn
#define LCD_DMA_Stream_IRQHandler        DMA1_Stream7_IRQHandler
#define LCD_DMA_FLAGS                    (DMA_HIFCR_CTCIF7 | DMA_HIFCR_CHTIF7 | \
                                          DMA_HIFCR_CTEIF7 | DMA_HIFCR_CDMEIF7 | \
                                          DMA_HIFCR_CFEIF7)
#define LCD_DMA_FLAG_INT                 DMA_HIFCR_CTCIF7
#define LCD_SPI                          SPI3
#define LCD_GPIO_AF                      LL_GPIO_AF_6        // SPI3 on PB.3/PB.5
#define LCD_SPI_PRESCALER                0                   // fastest

// The whole panel is used: 128x96, 4 bit per pixel (like TBS's own EdgeTX port).
#define LCD_W                            128
#define LCD_H                            96
#define LCD_DEPTH                        4

// ---------------------------------------------------------------------------
// SD Card — SDIO  [VERIFIED: PC.5 = card detect, SDIO on fixed F4 pins]
// freedomtx hal.h: SD_PRESENT_GPIO_PIN = GPIO_Pin_5 / GPIOC.
// STM32F4 SDIO hardware pins: PC.8-PC.11 = D0-D3, PC.12 = CLK, PD.2 = CMD.
// Note: PC.8-PC.12 are HARDWARE-FIXED for SDIO — do NOT use for other purposes
// (trainer pins must NOT be assigned here; -DRADIO_HAVE_NO_TRAINER required).
// SDIO_CK = SDIOCLK(48MHz) / (CLKDIV + 2).
// ---------------------------------------------------------------------------
// SD_PRESENT_GPIO (PC.05 card detect) is deliberately NOT defined: the card is internal and
// FreedomTX ignores the pin (SD_CARD_PRESENT() is always true). Read on every USB mass storage
// request, a bouncing contact made STORAGE_IsReady() answer "card not present" (13 times in a short
// session, no read/write error at all) and Windows dropped and re-mounted the disk.
//#define SD_PRESENT_GPIO                  GPIO_PIN(GPIOC, 5)  // PC.05
#define SD_SDIO_CLK_DIV(fq)             ((48000000 / (fq)) - 2)
#define SD_SDIO_INIT_CLK_DIV            SD_SDIO_CLK_DIV(400000)   // ~400 kHz init
#define SD_SDIO_TRANSFER_CLK_DIV        SD_SDIO_CLK_DIV(24000000) // 24 MHz transfer
// SDIO DMA: DMA2 Stream3 channel 4 (same as freedomtx; free of other users here).
// Without these the driver never sets up the DMA handle and the first read hard-faults.
#define SD_SDIO_DMA                      DMA2
#define SD_SDIO_DMA_STREAM               DMA2_Stream3
#define SD_SDIO_DMA_CHANNEL              LL_DMA_CHANNEL_4
#define SD_SDIO_DMA_IRQn                 DMA2_Stream3_IRQn
#define SD_SDIO_DMA_IRQHANDLER           DMA2_Stream3_IRQHandler

// ---------------------------------------------------------------------------
// Audio — DAC on PA.4, TIM6 trigger, DMA1_Stream5  [VERIFIED — freedomtx hal.h]
// ---------------------------------------------------------------------------
#define AUDIO_OUTPUT_GPIO                GPIO_PIN(GPIOA, 4)  // PA.04 / DAC_OUT1
#define AUDIO_DMA                        DMA1
#define AUDIO_DMA_Stream                 DMA1_Stream5
#define AUDIO_DMA_Stream_IRQn            DMA1_Stream5_IRQn
#define AUDIO_DMA_Stream_IRQHandler      DMA1_Stream5_IRQHandler
#define AUDIO_TIMER                      TIM6
#define AUDIO_MUTE_GPIO                  GPIO_PIN(GPIOD, 5)  // PD.05 [VERIFIED — freedomtx RADIO_TANGO AUDIO_MUTE_GPIO_PIN]
// No AUDIO_MUTE_DELAY / AUDIO_UNMUTE_DELAY, as in FreedomTX (tbs/hal.h does not define them):
// the amplifier is muted as soon as a sound ends and un-muted without waiting. With 500 ms /
// 150 ms every key or rotary beep kept the amplifier on almost permanently, and the panel
// noise (audible hum) came through the whole time.


// ---------------------------------------------------------------------------
// I2C Bus 1 — PB.8/PB.9  (used by crossfire blob for Hall sensors; host does not use)
// ---------------------------------------------------------------------------
#define I2C_B1                           I2C1
#define I2C_B1_GPIO_AF                   LL_GPIO_AF_4
#define I2C_B1_SCL_GPIO                  GPIO_PIN(GPIOB, 8)  // PB.08
#define I2C_B1_SDA_GPIO                  GPIO_PIN(GPIOB, 9)  // PB.09
#define I2C_B1_CLK_RATE                  400000


// ---------------------------------------------------------------------------
// No trainer physical connector on Tango 2.
// IMPORTANT: PC.8-PC.12 are STM32F4 SDIO hardware pins — never use for trainer.
// FreedomTX CMakeLists: set(HAVE_NO_TRAINER NO) but -DRADIO_HAVE_NO_TRAINER.
// Trainer via module bay (USART6 RX = PC.7) is possible but not implemented.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// S.Port max baudrate  [VERIFIED: freedomtx hal.h SPORT_MAX_BAUDRATE]
// ---------------------------------------------------------------------------
#define SPORT_MAX_BAUDRATE               400000
