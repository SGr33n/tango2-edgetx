/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * Event log for the Tango 2 port, see tango2_log.h.
 *
 * Line format:  <seconds since boot>.<10 ms> <text>\r\n
 * The ring lives in CCM (only the CPU touches it). When it is full the oldest bytes are dropped
 * and counted. The file is closed after every flush so a power loss costs at most the last ~2 s.
 * The log of the session in progress is always /LOGS/Tango2.log. At the first write of a boot the file left by
 * the previous session is renamed /LOGS/Tango2_YYYYMMDD_HHMMSS.log (date and time of its last write, so the names
 * sort by age) and a new /LOGS/Tango2.log is started; a file that passes 512 KB is rotated the same way. Only the
 * last 40 rotated files are kept (older ones, and the numbered TANGO2_NNNN.LOG of earlier builds, go first).
 */

#if defined(TANGO2_LOG) && !defined(BOOT) && !defined(SIMU)

#include "tango2_log.h"
#include "board.h"
#include "sdcard.h"
#include "rtc.h"
#include "timers_driver.h"
#include "hal/usb_driver.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define LOG_DIR       "/LOGS"          // EdgeTX's own folder (its data logs are NAME-date-time.csv)
#define LOG_PATH      LOG_DIR "/Tango2.log"   // the session in progress (long file names are on)
#define LOG_PREFIX    "Tango2_"        // rotated: Tango2_20261103_062231.log; earlier builds: TANGO2_20261103_062231.LOG, TANGO2_0007.LOG
#define LOG_SUFFIX    ".log"
#define LOG_KEEP      40u              // rotated files kept, the oldest ones are deleted
#define LOG_PRUNE_MAX 16u              // deletions per pass (bounds the time at boot)
#define LOG_MAX_SIZE  (512u * 1024u)
#define RING_SIZE     3072u            // bytes (CCM is tight; a configuration save prints ~2.3 KB at once)
#define LINE_MAX_LEN  128u
#define FLUSH_PACING  200u             // 10 ms ticks = 2 s

static uint8_t ring[RING_SIZE] __CCMRAM;
static volatile uint32_t ringHead;     // next byte to write (monotonic)
static volatile uint32_t ringTail;     // oldest byte not yet on the SD card (monotonic)
static volatile uint32_t lostBytes;
static bool bootMarked;
static bool sessionStarted;            // the previous session's file has been rotated

// Works before the scheduler starts, unlike taskENTER_CRITICAL().
static inline uint32_t irqSave() { uint32_t pm = __get_PRIMASK(); __disable_irq(); return pm; }
static inline void irqRestore(uint32_t pm) { __set_PRIMASK(pm); }

void tango2LogPrintf(const char* fmt, ...)
{
  char line[LINE_MAX_LEN];
  uint32_t t = get_tmr10ms();
  int n = snprintf(line, sizeof(line), "%5lu.%02lu ", (unsigned long)(t / 100), (unsigned long)(t % 100));
  if (n < 0 || n >= (int)sizeof(line) - 3) return;

  va_list ap;
  va_start(ap, fmt);
  int m = vsnprintf(line + n, sizeof(line) - n - 2, fmt, ap);
  va_end(ap);
  if (m < 0) return;
  n += m;
  if (n > (int)sizeof(line) - 3) n = sizeof(line) - 3;
  line[n++] = '\r';
  line[n++] = '\n';

  uint32_t pm = irqSave();
  for (int i = 0; i < n; i++) {
    if (ringHead - ringTail >= RING_SIZE) {      // full: drop the oldest byte
      ringTail++;
      lostBytes++;
    }
    ring[ringHead % RING_SIZE] = (uint8_t)line[i];
    ringHead++;
  }
  irqRestore(pm);
}

void tango2CyclesInit(void)
{
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CYCCNT = 0;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

uint32_t tango2Cycles(void)
{
  return DWT->CYCCNT;
}

void tango2LogTime(const char* tag)
{
  struct gtm t;
  gettime(&t);
  tango2LogPrintf("%s: RTC %04d-%02d-%02d %02d:%02d:%02d", tag, t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                  t.tm_hour, t.tm_min, t.tm_sec);
}

void tango2LogFile(const char* path)
{
  FILINFO info;
  FRESULT fr = f_stat(path, &info);
  if (fr != FR_OK) {
    tango2LogPrintf("file '%s': stat failed, FRESULT %d", path, (int)fr);
    return;
  }
  tango2LogPrintf("file '%s': size %lu, modified %04d-%02d-%02d %02d:%02d:%02d", path, (unsigned long)info.fsize,
                  1980 + (info.fdate >> 9), (info.fdate >> 5) & 0xF, info.fdate & 0x1F, info.ftime >> 11,
                  (info.ftime >> 5) & 0x3F, (info.ftime & 0x1F) * 2);
}

// Is `name` a rotated log, Tango2_YYYYMMDD_HHMMSS[_n].log (or the same in capitals), or one of the numbered TANGO2_NNNN.LOG of earlier builds?
static bool isRotatedLog(const char* name)
{
  const size_t pl = strlen(LOG_PREFIX), sl = strlen(LOG_SUFFIX), len = strlen(name);
  if (len < pl + 4 + sl) return false;
  if (strncasecmp(name, LOG_PREFIX, pl) != 0) return false;
  if (strcasecmp(name + len - sl, LOG_SUFFIX) != 0) return false;
  for (size_t i = pl; i < len - sl; i++) {
    char c = name[i];
    if (!((c >= '0' && c <= '9') || c == '_')) return false;
  }
  return true;
}

// Keep the newest LOG_KEEP rotated files: names sort by age (the numbered ones of earlier builds first).
static void pruneLogs()
{
  for (uint32_t pass = 0; pass < LOG_PRUNE_MAX; pass++) {
    DIR dir;
    FILINFO info;
    char oldest[40] = "";
    uint32_t count = 0;
    if (f_opendir(&dir, LOG_DIR) != FR_OK) return;
    while (f_readdir(&dir, &info) == FR_OK && info.fname[0]) {
      if (!isRotatedLog(info.fname) || strlen(info.fname) >= sizeof(oldest)) continue;
      count++;
      if (oldest[0] == 0 || strcasecmp(info.fname, oldest) < 0) strcpy(oldest, info.fname);
    }
    f_closedir(&dir);
    if (count <= LOG_KEEP || oldest[0] == 0) return;
    char path[52];
    snprintf(path, sizeof(path), LOG_DIR "/%s", oldest);
    if (f_unlink(path) != FR_OK) return;
    tango2LogPrintf("pruned %s (%lu rotated files, keeping %u)", oldest, (unsigned long)count, (unsigned)LOG_KEEP);
  }
}

// Rename /Tango2.log to Tango2_YYYYMMDD_HHMMSS.log with the date and time of its last write. Empty or missing: nothing.
static void rotateLog(const char* why)
{
  FILINFO info;
  if (f_stat(LOG_PATH, &info) != FR_OK) return;
  if (info.fsize == 0) {
    f_unlink(LOG_PATH);
    return;
  }
  const unsigned year = 1980u + (info.fdate >> 9), month = (info.fdate >> 5) & 0xF, day = info.fdate & 0x1F;
  const unsigned hour = info.ftime >> 11, minute = (info.ftime >> 5) & 0x3F, second = (info.ftime & 0x1F) * 2u;
  char path[52];
  for (unsigned n = 0; n < 100; n++) {
    if (n == 0)
      snprintf(path, sizeof(path), LOG_DIR "/%s%04u%02u%02u_%02u%02u%02u%s", LOG_PREFIX, year, month, day, hour, minute, second,
               LOG_SUFFIX);
    else
      snprintf(path, sizeof(path), LOG_DIR "/%s%04u%02u%02u_%02u%02u%02u_%u%s", LOG_PREFIX, year, month, day, hour, minute,
               second, n, LOG_SUFFIX);
    FILINFO other;
    if (f_stat(path, &other) == FR_OK) continue;    // that name is taken
    if (f_rename(LOG_PATH, path) == FR_OK)
      tango2LogPrintf("%s: previous log kept as %s (%lu bytes, last written %04u-%02u-%02u %02u:%02u:%02u)", why,
                      path + sizeof(LOG_DIR), (unsigned long)info.fsize, year, month, day, hour, minute, second);
    return;
  }
}

void tango2LogFlush(bool force)
{
  static uint32_t lastFlush;
  uint32_t now = get_tmr10ms();

  if (ringHead == ringTail) return;
  if (!force && (now - lastFlush) < FLUSH_PACING) return;
  if (!sdMounted() || getSelectedUsbMode() == USB_MASS_STORAGE_MODE) return;
  lastFlush = now;

  if (!bootMarked) {
    // First write of this session: date and time, if the radio has them.
    struct gtm t;
    gettime(&t);
    tango2LogPrintf("=== log opened, RTC %04d-%02d-%02d %02d:%02d:%02d ===",
                    t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    bootMarked = true;
  }

  if (!sessionStarted) {
    // First write of this session: the previous session's file becomes a dated one, this boot starts a new file.
    sessionStarted = true;
    f_mkdir(LOG_DIR);   // FR_EXIST is fine
    rotateLog("boot");
    pruneLogs();
    tango2LogPrintf("log file %s", LOG_PATH);
  }

  FIL f;
  if (f_open(&f, LOG_PATH, FA_OPEN_APPEND | FA_WRITE) != FR_OK) return;

  uint8_t chunk[256];
  for (;;) {
    uint32_t tail = ringTail;
    uint32_t avail = ringHead - tail;
    if (avail == 0) break;
    uint32_t n = avail > sizeof(chunk) ? sizeof(chunk) : avail;

    uint32_t pm = irqSave();
    tail = ringTail;                              // may have moved if the ring overflowed
    avail = ringHead - tail;
    n = avail > sizeof(chunk) ? sizeof(chunk) : avail;
    for (uint32_t i = 0; i < n; i++) chunk[i] = ring[(tail + i) % RING_SIZE];
    irqRestore(pm);
    if (n == 0) break;

    UINT written = 0;
    if (f_write(&f, chunk, n, &written) != FR_OK || written != n) break;

    pm = irqSave();
    if (ringTail == tail) ringTail = tail + n;    // otherwise the ring already dropped them
    irqRestore(pm);
  }

  if (lostBytes) {
    uint32_t lost = lostBytes;
    lostBytes = 0;
    tango2LogPrintf("--- %lu bytes of log lost (ring full) ---", (unsigned long)lost);
  }
  const bool tooBig = f_size(&f) > LOG_MAX_SIZE;
  f_close(&f);
  if (tooBig) {
    // Too big: this file is rotated and the next flush starts a new /Tango2.log.
    rotateLog("size limit");
    pruneLogs();
    tango2LogPrintf("log continues from the previous file, now %s", LOG_PATH);
  }
}

#endif
