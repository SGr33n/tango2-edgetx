/*
 * Linker layout for TBS Tango 2 (STM32F407xG, 1MB flash).
 *
 * Differs from the generic stm32f40x layout in three ways:
 *
 *  1. Flash: 768K (0x08000000–0x080BFFFF) — upper 256K reserved for the TBS
 *     Crossfire co-processor firmware blob (0x080C0000–0x080FFFFF).
 *
 *  2. CCM origin: 0x10000400 — the first 1KB of CCM (0x10000000–0x100003FF)
 *     is reserved for CrossfireSharedData, which the crossfire blob and
 *     EdgeTX both access via a hardcoded pointer (not via a linker symbol).
 *     Starting CCM from +0x400 ensures .data/.bss never overwrite that region.
 *
 *  3. Heap end: 0x20015000 — the crossfire blob's .data/.bss/stack occupies
 *     SRAM from 0x20015000 to 0x20020000; EdgeTX heap must not cross that.
 */

STACK_ADDRESS = ORIGIN(CCM) + LENGTH(CCM);
MAIN_STACK_SIZE = 1024;
BOOTLOADER_SIZE = 0xC000;  /* TBS bootloader is 48KB; firmware starts at 0x0800C000 */
MIN_HEAP_SIZE = 0;

/* Heap is capped at crossfire SRAM boundary. */
HEAP_ADDRESS = 0x20015000;

MEMORY
{
  FLASH (rx) : ORIGIN = 0x08000000, LENGTH = 768K
  RAM   (xrw): ORIGIN = 0x20000000, LENGTH = 128K
  /* First 1KB of CCM reserved for CrossfireSharedData at 0x10000000. */
  CCM   (xrw): ORIGIN = 0x10000400, LENGTH = 64K - 0x400
}

REGION_ALIAS("REGION_BOOTLOADER",   FLASH);
REGION_ALIAS("REGION_ISR_VECT",     FLASH);
REGION_ALIAS("REGION_TEXT",         FLASH);
REGION_ALIAS("REGION_TEXT_STORAGE", FLASH);

REGION_ALIAS("REGION_DATA", CCM);
REGION_ALIAS("REGION_BSS",  CCM);
REGION_ALIAS("REGION_RAM",  RAM);
