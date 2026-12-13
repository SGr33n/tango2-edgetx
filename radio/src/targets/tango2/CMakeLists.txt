option(DISK_CACHE "Enable SD card disk cache" OFF)
option(SHUTDOWN_CONFIRMATION "Shutdown confirmation" OFF)
option(LCD_DUAL_BUFFER "Dual LCD Buffer" OFF)

option(PXX1 "PXX1 protocol support" OFF)
option(PXX2 "PXX2 protocol support" OFF)
option(INTERNAL_MODULE_CRSF "Support for CRSF internal module" ON)
# The Crossfire co-processor is the only RF; make it the internal module by
# default so EdgeTX runs its CRSF logic (model ID, ping, bind, Lua) over the
# shared-memory FIFOs.
set(DEFAULT_INTERNAL_MODULE CROSSFIRE CACHE STRING "Default internal module")

set(HARDWARE_EXTERNAL_MODULE YES)
set(PWR_BUTTON "PRESS" CACHE STRING "Pwr button type (PRESS/SWITCH)")

# STM32F407xG: 1MB flash (not xE); upper 256KB reserved for Crossfire blob.
set(CPU_TYPE STM32F4)
set(CPU_TYPE_FULL STM32F407xG)

set(TARGET_LINKER_DIR stm32f40x_tango2)

set(HSE_VALUE 8000000)   # 8 MHz crystal (verified from FreedomTX PLL_M=4, PLL_N=168)
# RTC_BACKUP_RAM is OFF on purpose: rambackupWrite() writes up to 4 KB at BKPSRAM_BASE (0x40024000),
# which is where the TBS bootloader (indices 0-7), our own markers (indices 10/11) and the Crossfire
# blob's primary parameter store (0x40024040...) live. FreedomTX moves it to +0x800 (storage/rtc_backup.cpp).
# Without it an unexpected (watchdog) reboot reloads radio.yml/models from the SD card, which works here.
#set(RTC_BACKUP_RAM YES)
set(HAPTIC YES)
set(USB_CHARGER YES)
set(SDCARD YES)
set(EEPROM SDCARD)
set(TARGET_DIR tango2)
set(FLAVOUR tango2)

# PCBTARANIS + PCBX7: FreedomTX itself defines these for the TBS target,
# so EdgeTX GUI, bitmaps, and navigation code are already compatible.
add_definitions(-DPCBTARANIS)
add_definitions(-DPCBX7)
add_definitions(-DRADIO_TANGO2)

# Chip family defines expected by EdgeTX STM32F4 common code
add_definitions(-DSTM32F407xx)

# Hardware feature flags (mirrors FreedomTX tbs/CMakeLists.txt)
add_definitions(-DPWR_BUTTON_${PWR_BUTTON})
add_definitions(-DSOFTWARE_VOLUME)
add_definitions(-DBATT_CRITICAL_SHUTDOWN)
# MANUFACTURER_TBS and LCD_HORIZONTAL/VERTICAL_INVERT now come from hw_defs/tango2.json (identity, display)
add_definitions(-DEEPROM_VARIANT=0x8000)


# Rotary encoder direction (verified from FreedomTX: -DENABLE_ROTARY_INVERSE)
add_definitions(-DENABLE_ROTARY_INVERSE)

# Hall-effect stick calibration (from FreedomTX: set(RADIO_CALIBRATION_HALL YES))
add_definitions(-DRADIO_CALIBRATION_HALL)
# The rotary encoder also edits the trims (no trim keys on the radio)
add_definitions(-DUSE_ROTARY_TRIMS)

# Third USB mode "USB Serial (VCP)" always on (owner's decision, 2026-11-01). Forced so that a stale
# or explicit -DUSB_SERIAL=OFF in the CMake cache cannot drop it. Windows needs the usbser driver.
set(USB_SERIAL ON CACHE BOOL "Enable USB serial (CDC)" FORCE)

# Serial passthrough to the external module over USB (CLI "serialpassthrough rfmod 1 ..."), as the
# Jumper T-Pro S (taranis/CMakeLists.txt, TPROS). It needs the CLI. The internal module is the
# blob's virtual port: cli.cpp refuses "rfmod 0" there (INTMODULE_VIRTUAL_SERIAL).
set(CLI ON CACHE BOOL "Command Line Interface" FORCE)
set(ENABLE_SERIAL_PASSTHROUGH ON CACHE BOOL "Enable serial passthrough" FORCE)

# Small (nano) external module bay: the Jumper AION Nano fits. As the T-Pro S.
set(MODULE_SIZE_SML YES)

# Event log to /LOGS/Tango2.log on the SD card: off by default.
# Build with -DTANGO2_LOG=ON
option(TANGO2_LOG "Tango 2 event log on the SD card (/LOGS/Tango2.log)" OFF)
if(TANGO2_LOG)
  add_definitions(-DTANGO2_LOG)
endif()

# No trainer physical connector (from FreedomTX: set(RADIO_HAVE_NO_TRAINER YES))
add_definitions(-DRADIO_HAVE_NO_TRAINER)
add_definitions(-DHARDWARE_EXTERNAL_MODULE)

# No model bitmap. Needed (checked 2026-11-02): LEN_BITMAP_NAME is 0 on 128-pixel LCDs, so ModelHeader has no
# bitmap field, but our 4-bit GUI engine makes LCD_DEPTH > 1 and the bitmap code would be built without it.
add_definitions(-DMODEL_HAVE_NO_BITMAP)

add_definitions(-DDEFAULT_MODE=2)   # as freedomtx (tbs/CMakeLists.txt:91); the throttle is on the left stick

# CRSF internal module
if(INTERNAL_MODULE_CRSF)
  add_definitions(-DHARDWARE_INTERNAL_MODULE)
  add_definitions(-DINTERNAL_MODULE_CRSF)
endif()

if(USB_CHARGER)
  add_definitions(-DUSB_CHARGER)
endif()

if(HAPTIC)
  add_definitions(-DHAPTIC)
endif()

# GUI: 128x64 1-bit, same as FrSky X7 family
# Physical display is 128x96 4-bit, but EdgeTX GUI layer runs at 128x64.
# The lcd_driver_spi.cpp sends 128x64 content; lower 32 rows will be blank.
set(GUI_DIR 128x64)
set(BITMAPS_DIR 128x64)
set(NAVIGATION_TYPE x7)
set(BITMAPS_TARGET 9x_bitmaps)
set(FONTS_TARGET 9x_fonts_1bit)
set(LCD_DRIVER lcd_driver_spi.cpp)
set(GVAR_SCREEN model_gvars.cpp)

set(PPM_LIMITS_SYMETRICAL YES)
set(ROTARY_ENCODER YES)
set(USE_RTC_CLOCK YES)
# The Taranis CMake turns USE_RTC_CLOCK into -DRTCLOCK; this target has its own CMakeLists, so
# do it here (Date/Time in Radio Setup, clock on the main screen, rtcInit(), file timestamps).
add_definitions(-DRTCLOCK)
set(RGBLEDS YES)

# Reuse existing common GUI sources (same set as FreedomTX tbs/CMakeLists.txt)
set(GUI_SRC ${GUI_SRC}
  model_input_edit.cpp
  model_mix_edit.cpp
  model_display.cpp
  radio_diagkeys.cpp
  radio_diaganas.cpp
  view_channels.cpp
  view_telemetry.cpp
  view_about.cpp
  bmp.cpp
  ../screenshot.cpp
)

# Source directory
set(TARGET_SRC_DIR targets/${TARGET_DIR})

# Sources shared between bootloader and firmware.
# haptic_driver, backlight_driver, lcd_driver_spi, and usb_charger_driver
# are copied from targets/taranis — they are pure macro-driven and work
# unmodified because tango2/hal.h defines the same macro names.
set(BOARD_COMMON_SRC
  ${TARGET_SRC_DIR}/board.cpp
  ${TARGET_SRC_DIR}/haptic_driver.cpp
  ${TARGET_SRC_DIR}/backlight_driver.cpp
  ${TARGET_SRC_DIR}/${LCD_DRIVER}
  targets/common/arm/stm32/abnormal_reboot.cpp
  targets/common/arm/stm32/delays_driver.cpp
  targets/common/arm/stm32/flash_driver.cpp
  targets/common/arm/stm32/pwr_driver.cpp
  targets/common/arm/stm32/rtc_driver.cpp
  targets/common/arm/stm32/watchdog_driver.cpp
  targets/common/arm/stm32/rotary_encoder_driver.cpp
)

# Bootloader board library
add_library(board_bl OBJECT EXCLUDE_FROM_ALL
  ${BOARD_COMMON_SRC}
  ${RADIO_SRC_DIR}/gui/common/stdlcd/boot_menu.cpp
)
set(BOOTLOADER_SRC ${BOOTLOADER_SRC} $<TARGET_OBJECTS:board_bl>)

# Firmware board library
add_library(board OBJECT EXCLUDE_FROM_ALL
  ${BOARD_COMMON_SRC}
  targets/common/arm/stm32/audio_dac_driver.cpp
  targets/common/arm/stm32/delays_driver.cpp
  targets/common/arm/stm32/heartbeat_driver.cpp
  targets/common/arm/stm32/mixer_scheduler_driver.cpp
  targets/common/arm/stm32/module_timer_driver.cpp
  targets/common/arm/stm32/stm32_pulse_driver.cpp
  targets/common/arm/stm32/stm32_softserial_driver.cpp
  targets/common/arm/stm32/stm32_switch_driver.cpp
  targets/common/arm/stm32/trainer_driver.cpp
  targets/common/arm/stm32/stm32_rgbleds.cpp
)
set(FIRMWARE_SRC ${FIRMWARE_SRC} $<TARGET_OBJECTS:board>)

if(USB_CHARGER)
  target_sources(board PRIVATE ${TARGET_SRC_DIR}/usb_charger_driver.cpp)
endif()

# Crossfire co-processor driver — firmware only (needs FreeRTOS, not in bootloader)
if(INTERNAL_MODULE_CRSF)
  target_sources(board PRIVATE ${TARGET_SRC_DIR}/crossfire_driver.cpp)
  target_sources(board PRIVATE ${TARGET_SRC_DIR}/crossfire_sd.cpp)
  target_sources(board PRIVATE ${TARGET_SRC_DIR}/agent_usb.cpp)
  target_sources(board PRIVATE ${TARGET_SRC_DIR}/tango2_log.cpp)
endif()

if(RGBLEDS)
  add_definitions(-DRGBLEDS)
endif()

# Use SDIO for SD card (no STORAGE_USE_SDCARD_SPI defined).
# The SDIO driver in diskio_sdio.cpp uses the hardware-fixed F4 SDIO pins:
# PC.8-PC.11 = D0-D3, PC.12 = CLK, PD.2 = CMD.
# These match the Tango 2 hardware (verified: SD_PRESENT = PC.5).
add_definitions(-DSTORAGE_USE_SDIO)
# Protect SD card config files from accidental overwrite (from FreedomTX: -DSD_CONFIG_PROTECTION)
add_definitions(-DSD_CONFIG_PROTECTION)

if(DISK_CACHE)
  set(SRC ${SRC} disk_cache.cpp)
  add_definitions(-DDISK_CACHE)
endif()

if(LCD_DUAL_BUFFER)
  add_definitions(-DLCD_DUAL_BUFFER)
endif()

set(SRC ${SRC}
  io/frsky_firmware_update.cpp
  io/multi_firmware_update.cpp
)

set(RADIO_DEPENDENCIES ${RADIO_DEPENDENCIES} ${BITMAPS_TARGET})
