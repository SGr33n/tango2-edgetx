# EdgeTX for TBS Tango 2

Unofficial port of [EdgeTX](https://github.com/EdgeTX/edgetx) to the **TBS Tango 2** RC transmitter.

---

## Hardware

| Component | Details |
|-----------|---------|
| MCU | STM32F407xG — 168 MHz, 1MB flash, 192KB SRAM + 64KB CCM |
| Display | 128×96 4-bit OLED via SPI3 (EdgeTX GUI draws natively at 128×96, 4 bit per pixel) |
| RF co-processor | TBS Crossfire blob in upper 256KB of flash (0x080C0000) |
| Sticks | Hall-effect sensors — read by crossfire co-processor, not ADC |
| Storage | MicroSD via SDIO |
| Battery | 1S LiPo with USB charging |
| LED | 1× WS2812 RGB |
| Haptic | Motor driver via TIM3 PWM |

---

## Project Structure

This repository is the EdgeTX fork itself: upstream EdgeTX plus the Tango 2
target, with the porting project in `tango2/`.

```
<repo root>/
├── radio/  cmake/  companion/ ...   EdgeTX tree (Tango 2 target included)
└── tango2/
    ├── README.md  NOTICE
    └── tools/    SD-card builder and the bw128x96 SD overlay
```

```bash
git clone --recurse-submodules https://github.com/SGr33n/tango2-edgetx.git
```

The FreedomTX reference tree is not versioned here — clone it inside the repo
when needed (it is excluded from git):

```bash
git clone --branch 2.3-freedomtx https://github.com/tbs-fpv/freedomtx.git
```

SD card contents and build output are likewise local only: reproducible
from the official EdgeTX package (`tango2/tools/make-sdcard.sh`).

### New files in the EdgeTX tree

```
radio/src/targets/tango2/
├── CMakeLists.txt           # Build configuration
├── hal.h                    # All GPIO/peripheral pin assignments
├── board.h                  # Board constants (battery, flash layout)
├── board.cpp                # boardInit(), boardOff()
├── crossfire_driver.h       # Crossfire co-processor public API
├── crossfire_driver.cpp     # Full crossfire driver
├── crossfire_shared_mem.h   # Shared memory interface with crossfire blob
├── backlight_driver.cpp
├── haptic_driver.cpp
├── lcd_driver_spi.cpp
├── crossfire_sd.h/.cpp      # SD file service for the blob (CRSF 0x3A, only under /CROSSFIRE/)
├── agent_usb.h/.cpp         # USB «TBS Agent» mode: bridge between TBS Agent (WebHID) and the blob
├── usbd_hid_agent.h/.c      # vendor HID class 04D8:F94C used by the Agent mode
├── tango2_log.h/.cpp        # optional event log (-DTANGO2_LOG=ON), one file per boot
├── usb_charger_driver.cpp
└── usb_descriptor.h

radio/src/boards/generic_stm32/linker/stm32f40x_tango2/
├── layout.ld                # Memory map (768K flash, CCM at +1KB offset)
└── extra_sections.ld        # Includes generic + adds safety ASSERT

radio/src/boards/hw_defs/tango2.json   # ADC/switch hardware definitions
```

---

## Build

**Prerequisites**: `arm-none-eabi-gcc`, `cmake`, Python 3.

```bash
cd edgetx

# Configure
cmake -B build/tango2/arm-none-eabi \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain/arm-none-eabi.cmake \
  -DPCB=TANGO2 \
  -DTRANSLATIONS=EN

# Build firmware
cmake --build build/tango2/arm-none-eabi --target firmware

# Outputs (nested one level down): build/tango2/arm-none-eabi/arm-none-eabi/
#   firmware.bin        <- the file to flash with the TBS-bootloader flashers
#                          (for example the one on the website); starts at 0x0800C000,
#                          never use it with DFU/Buddy stock
#   radio/src/firmware.map
```
---

## Flash Layout

```
0x08000000  48KB   TBS bootloader (BOOTLOADER_SIZE=0xC000) — do NOT overwrite
0x0800C000 720KB   EdgeTX firmware  ← our firmware lives here
0x080C0000 256KB   TBS Crossfire co-processor blob — do NOT overwrite
```

**Before flashing, read the instructions on https://wingman.sergiodefalco.com (including the page called "SD").** In short: flash the raw
`firmware.bin` through the TBS bootloader (radio in the bootloader: key E held while plugging the USB cable) with
the flasher on the website; it writes only the app area `0x0800C000-0x080BFFFF`. Recovery: the original firmware
can be restored with TBS Agent. Never EdgeTX's `flash*` targets, never raw `firmware.bin` via DFU, never
`bootloader.bin`.

The crossfire blob is a standalone STM32 application. EdgeTX runs it as a FreeRTOS task
and communicates via a shared struct at CCM base (0x10000000).

**Flash address: `0x0800C000`** (verified from firmware.elf `.isr_vector` VMA).

---

## Current Status

Runs on the real radio since 2026-10-30.

### Verified on the radio (up to build 97, 2026-11-02)

- Display 128×96 4 bit, rotary encoder and keys, SD card, audio, haptic, status LED, battery voltage
- Hall sticks (through the blob) with a 9-point calibration page, rotary trims
- Crossfire co-processor: bind, telemetry, link statistics, shutdown with the configuration saved
  (`/CROSSFIRE/EEPROM.bin`), receiver update; external module
- USB Storage, USB Serial menu entry, and the USB «TBS Agent» mode: TBS Agent M updates the Crossfire
  (blob) and writes the receiver packs to `/CROSSFIRE/OTA/`
- Charging LED, RTC (set by hand in Radio Setup)

### Built, not yet tried

- Build 98 (SD file kept open, startup wait for the blob, numbered logs) and build 99 (service task
  without sleep, detailed SD timings in the log).

### Not done / out of scope

- Updating the radio's own firmware from TBS Agent (stage C), the TBS Mambo, the ESP32
  WiFi module (runs by itself, own web page), the EdgeTX bootloader (would overwrite the TBS one).

---

## Key Architecture Notes

### Why a custom linker script?

EdgeTX's generic STM32F4 linker puts `.data` at CCM origin `0x10000000` — the same
address where the crossfire blob expects to find `CrossfireSharedData`. This would
silently corrupt the IPC struct at boot.

The fix: `stm32f40x_tango2/layout.ld` starts CCM at `0x10000400`, reserving the first
1KB for the crossfire struct. A linker ASSERT verifies this at every build.

### Why does the mixer not `mixerSchedulerISRTrigger()` from crossfire?

The crossfire blob sets `mixer_schedule = 1` in shared memory to request a mixer run
(FreedomTX pattern). In EdgeTX, the mixer scheduler already runs on its own timer
(TIM12; 4 ms by default, or the internal CRSF module period / blob timing sync).
Calling `mixerSchedulerISRTrigger()` from `crossfireServiceLoop()` would double-trigger
the mixer at random times. The flag is simply cleared.

### TIM8 + TIM13 composite handler

TIM8 (external module) and TIM13 (crossfire notification timer) share `TIM8_UP_TIM13_IRQn`.
`module_ports.cpp` normally defines `TIM8_UP_TIM13_IRQHandler` via the
`EXTMODULE_TIMER_IRQHandler` macro. For Tango 2, that macro is renamed to
`_tango2_extmodule_tim8_update_isr` in `hal.h`, allowing `crossfire_driver.cpp` to own
the real vector and dispatch to both TIM8 and TIM13 handlers.

### "Subsystems" firmware (not needed)

The TBS OTA update process also flashes "Subsystems" firmware. This is the ESP32
WiFi/agent UI firmware on a completely separate chip. EdgeTX does not use the ESP32;
it does not need to be flashed or interacted with.

---

## Reference

- **FreedomTX** (TBS's EdgeTX fork, source of truth for hardware config): `freedomtx/`
- **EdgeTX upstream**: https://github.com/EdgeTX/edgetx
- **TBS Crossfire protocol**: documented in FreedomTX `radio/src/io/crsf/`
- **STM32F407 reference manual**: RM0090
