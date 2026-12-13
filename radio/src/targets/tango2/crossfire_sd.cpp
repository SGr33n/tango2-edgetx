/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * Based on code from FreedomTX (TBS) - https://github.com/tbs-fpv/freedomtx
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * SD card service for the Crossfire blob, CRSF frame type 0x3A.
 *
 * Frame: [sync][len][0x3A][dst][org][sub][payload...][crc8]  (all integers big-endian)
 * Sub-commands and layouts follow FreedomTX (libcrsf, crsf_write.h / crossfire.cpp):
 *   1 OPEN   req: path[53] size[4]            reply: path[53] size[4]   (creates dirs and file)
 *   2 CLOSE  req: -                           reply: -
 *   3 READ   req: addr size chunk isReply     reply: addr size chunk isReply=1 payload[44]
 *   4 WRITE  req: addr size chunk isReply payload[44]   reply (5 ACK): chunk[4]
 *   6 ERASE  req: path[53]                    reply: -
 *   7 MOUNT  req: -                           reply: isMounted[1]
 *   8 LIST   implemented (doList): FreedomTX layout (crossfire.cpp, LIBCRSF_REMOTE_SD_LIST_FILES), only below /CROSSFIRE:
 *            req: file_num[2] file_size[4] filename[51] (filename = directory); file_num == 0 -> reply the entry count
 *            in file_num; file_num == n > 0 -> reply entry n (file_num, file_size, filename). Restricted to /CROSSFIRE
 *            (receiver updates are in /CROSSFIRE/OTA/).
 *
 * As FreedomTX, the file chosen by OPEN stays open until CLOSE (or the next OPEN), and sequential READ/WRITE requests
 * only read or write: no open/seek/close per 44-byte request (that cost ~9 ms each in build 97, ~100 s to verify a
 * receiver file). A request for an earlier address re-opens the file, a later one seeks.
 * Differences from FreedomTX, on purpose:
 *  - only files under /CROSSFIRE/ are reachable (the blob keeps its EEPROM.bin backup there);
 *  - crossfireSdCloseFile() closes (and so flushes) the file before the card is handed to the USB host or the radio
 *    powers off: edgeTxClose() calls it.
 */

#include "crossfire_sd.h"
#include "crossfire_shared_mem.h"
#include "agent_usb.h"
#include "crossfire_driver.h"
#include "sdcard.h"
#include "crc.h"
#include "telemetry/crossfire.h"
#include "tango2_log.h"
#include "hal/watchdog_driver.h"
#include "os/time.h"
#include "os/task.h"

#include <FreeRTOS/include/FreeRTOS.h>
#include <FreeRTOS/include/task.h>

#include <string.h>
#include <strings.h>

enum {
  SD_OPEN = 1,
  SD_CLOSE = 2,
  SD_READ = 3,
  SD_WRITE = 4,
  SD_WRITE_ACK = 5,
  SD_ERASE = 6,
  SD_MOUNT_STATUS = 7,
  SD_LIST = 8,
};

static constexpr uint8_t  CRSF_TYPE_SD = 0x3A;
static constexpr uint32_t SD_PATH_SIZE = 53;
static constexpr uint32_t SD_PAYLOAD_SIZE = 44;
static constexpr uint32_t REPLY_TIMEOUT_MS = 300;

// frame offsets
static constexpr uint32_t F_DST = 3;
static constexpr uint32_t F_ORG = 4;
static constexpr uint32_t F_SUB = 5;
static constexpr uint32_t F_DATA = 6;

static char _path[SD_PATH_SIZE + 1];   // file selected by the last OPEN ("" = none)
static FIL _file;                      // the open file, valid while _fileOpen
static bool _fileOpen;
static uint32_t _filePos;              // where the next sequential read/write lands
// Whether the blob is woken after this request (crossfireSdRequest() returns it). As FreedomTX
// (crsfRemoteRelatedHandler(), io/crsf/crossfire.cpp): yes at the end of every request, except after the error exits that
// `return` early there (a failed read or write): the blob then waits for its own timeout and starts that block again.
static bool _wake;

// The service task and the menus task (crossfireSdCloseFile()) both reach this state.
static mutex_handle_t _lock;
static bool _lockReady;
static bool _hold;                     // the card is being handed over: requests are ignored
static volatile bool _ready;           // the SD card has been initialised

void crossfireSdInit(void)
{
  if (_lockReady) return;
  mutex_create(&_lock);
  _lockReady = true;
}

void crossfireSdSetReady(void) { _ready = true; }
bool crossfireSdReady(void) { return _ready; }

bool crossfireRxPushFrame(uint8_t first, const uint8_t* rest, uint32_t restLen)
{
  bool ok;
  taskENTER_CRITICAL();
  ok = crossfireSharedData.crsf_rx.hasSpace(restLen + 1);
  if (ok) {
    crossfireSharedData.crsf_rx.push(first);
    for (uint32_t i = 0; i < restLen; i++)
      crossfireSharedData.crsf_rx.push(rest[i]);
  }
  taskEXIT_CRITICAL();
  return ok;
}

static uint32_t rd32(const uint8_t* p)
{
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint8_t* wr32(uint8_t* p, uint32_t v)
{
  *p++ = v >> 24; *p++ = v >> 16; *p++ = v >> 8; *p++ = v;
  return p;
}

// `path` is SD_PATH_SIZE bytes from the frame, not necessarily terminated.
static bool pathAllowed(const uint8_t* raw)
{
  char path[SD_PATH_SIZE + 1];
  memcpy(path, raw, SD_PATH_SIZE);
  path[SD_PATH_SIZE] = 0;

  static const char root[] = "/CROSSFIRE/";
  if (strncasecmp(path, root, sizeof(root) - 1) != 0) return false;
  if (path[sizeof(root) - 1] == 0) return false;    // a directory, not a file
  if (strstr(path, "..") != nullptr) return false;
  return true;
}

static void setPath(const uint8_t* raw)
{
  memcpy(_path, raw, SD_PATH_SIZE);
  _path[SD_PATH_SIZE] = 0;
}

static FRESULT closeFile()
{
  FRESULT fr = FR_OK;
  if (_fileOpen) {
    fr = f_close(&_file);
    _fileOpen = false;
  }
  return fr;
}

void crossfireSdCloseFile(void)
{
  if (!_lockReady) return;
  mutex_lock(&_lock);                          // waits for a request in progress
  _hold = true;
  if (_fileOpen) {
    [[maybe_unused]] FRESULT fr = closeFile();
    T2LOG("sd: file closed by the host, FRESULT %d", (int)fr);
  }
  mutex_unlock(&_lock);
}

void crossfireSdResume(void)
{
  _hold = false;
}

// Open _path (creating it) unless it is already open.
static bool ensureOpen()
{
  if (_fileOpen) return true;
  FRESULT fr = f_open(&_file, _path, FA_OPEN_ALWAYS | FA_READ | FA_WRITE);
  if (fr != FR_OK) {
    T2LOG("sd: open '%s' failed, FRESULT %d", _path, (int)fr);
    return false;
  }
  _fileOpen = true;
  _filePos = 0;
  return true;
}

// Position the file at `chunk`: nothing when it is already there, a seek forward or backward otherwise.
static bool seekTo(uint32_t chunk)
{
  if (_filePos == chunk) return true;
  if (f_lseek(&_file, chunk) != FR_OK) return false;
  _filePos = chunk;
  return true;
}

static void sendReply(uint8_t dst, uint8_t sub, const uint8_t* payload, uint32_t plen)
{
  uint8_t buf[70];
  uint32_t len = 4 + plen + 1;                // type, dst, org, sub, payload, crc
  uint32_t total = len + 2;
  if (total > sizeof(buf)) return;

  buf[0] = UART_SYNC;
  buf[1] = len;
  buf[2] = CRSF_TYPE_SD;
  buf[3] = dst;
  buf[4] = RADIO_ADDRESS;
  buf[5] = sub;
  if (plen) memcpy(&buf[F_DATA], payload, plen);
  buf[total - 1] = crc8(&buf[2], len - 1);

  uint32_t waited = 0;
  if (tango2AgentOwnsAddress(dst)) {          // the request came from the PC (TBS Agent over USB)
    while (!tango2AgentSendFrame(buf, total)) {
      if (waited++ >= REPLY_TIMEOUT_MS) return;
      WDG_RESET();
      vTaskDelay(pdMS_TO_TICKS(1));
    }
    return;
  }
  while (!crossfireRxPushFrame(buf[0], &buf[1], total - 1)) {
    if (waited++ >= REPLY_TIMEOUT_MS) return;
    WDG_RESET();
    vTaskDelay(pdMS_TO_TICKS(1));
  }
}

static void doOpen(const uint8_t* f, uint32_t total)
{
  if (total < F_DATA + SD_PATH_SIZE + 4 + 1) return;
  if (!pathAllowed(&f[F_DATA])) {
    char shown[SD_PATH_SIZE + 1];
    memcpy(shown, &f[F_DATA], SD_PATH_SIZE);
    shown[SD_PATH_SIZE] = 0;
    T2LOG("sd: open REFUSED path '%s'", shown);
    _path[0] = 0;
    return;
  }
  setPath(&f[F_DATA]);

  // create the directories on the way, as FreedomTX does
  char dir[SD_PATH_SIZE + 1];
  strcpy(dir, _path);
  for (char* s = dir + 1; *s; s++) {
    if (*s == '/') {
      *s = 0;
      f_mkdir(dir);
      *s = '/';
    }
  }

  closeFile();                                 // a file still open from before: as FreedomTX, close it first
  if (!ensureOpen()) return;
  uint32_t size = f_size(&_file);
  T2LOG("sd: open '%s' ok, size %lu", _path, (unsigned long)size);
  T2LOG_TIME("sd open");

  uint8_t reply[SD_PATH_SIZE + 4];
  memcpy(reply, &f[F_DATA], SD_PATH_SIZE);
  wr32(&reply[SD_PATH_SIZE], size);
  sendReply(f[F_ORG], SD_OPEN, reply, sizeof(reply));
}

// Length of this chunk, or 0 if `chunk` is outside [addr, addr+size).
static uint32_t chunkLen(uint32_t addr, uint32_t size, uint32_t chunk)
{
  if (chunk < addr || chunk - addr >= size) return 0;
  uint32_t left = size - (chunk - addr);
  return left > SD_PAYLOAD_SIZE ? SD_PAYLOAD_SIZE : left;
}

// Receiver updates read a file of ~230 KB in 44-byte requests (~5000 of them). A log line per request (and the SD
// writes that flushing it needs) slowed the very card the blob reads and made it restart blocks, so only the first
// read, every 256th, the failures, the slow ones and a summary at CLOSE are logged.
static uint32_t _rdCount, _rdBytes, _rdSlowest, _rdSlow;
static uint32_t _rdUsSum, _rdUsMax, _rdSeekUsSum, _rdFirstMs;       // time inside doRead() in us, and the first read's tick
static uint32_t _wrCount, _wrUsSum, _wrUsMax, _wrFirstMs;           // the same for writes
#define SD_READ_LOG_EVERY  256
#define SD_READ_SLOW_MS    30

static void doRead(const uint8_t* f, uint32_t total)
{
  if (total < F_DATA + 13 + 1 || !_path[0]) return;
  uint32_t addr = rd32(&f[F_DATA]);
  uint32_t size = rd32(&f[F_DATA + 4]);
  uint32_t chunk = rd32(&f[F_DATA + 8]);
  uint32_t n = chunkLen(addr, size, chunk);
  if (n == 0) {
    T2LOG("sd: read ignored, chunk %lu outside addr %lu size %lu", (unsigned long)chunk, (unsigned long)addr,
          (unsigned long)size);
    return;
  }

  uint32_t t0 = time_get_ms();
  uint32_t c0 = tango2Cycles();
  if (_rdCount == 0) _rdFirstMs = t0;
  if (!ensureOpen()) {
    _wake = false;
    return;
  }

  uint8_t reply[13 + SD_PAYLOAD_SIZE];
  memset(reply, 0, sizeof(reply));
  UINT got = 0;
  bool ok = f_size(&_file) >= addr + size && seekTo(chunk);
  uint32_t c1 = tango2Cycles();                // end of the seek, start of the data read
  ok = ok && f_read(&_file, &reply[13], n, &got) == FR_OK;
  uint32_t c2 = tango2Cycles();
  if (ok) _filePos = chunk + got;
  else closeFile();                            // unknown position now: the next request opens again
  uint32_t ms = time_get_ms() - t0;
  uint32_t us = (c2 - c0) / T2_CYCLES_PER_US;
  _rdUsSum += us;
  _rdSeekUsSum += (c1 - c0) / T2_CYCLES_PER_US;
  if (us > _rdUsMax) _rdUsMax = us;

  if (_rdCount == 0 || (_rdCount % SD_READ_LOG_EVERY) == 0 || !ok)
    T2LOG("sd: read #%lu addr %lu size %lu chunk %lu n %lu -> %s (%lu ms, %lu us)", (unsigned long)_rdCount,
          (unsigned long)addr, (unsigned long)size, (unsigned long)chunk, (unsigned long)got, ok ? "ok" : "FAILED",
          (unsigned long)ms, (unsigned long)us);
  if (ms >= SD_READ_SLOW_MS) {
    _rdSlow++;
    T2LOG("sd: slow read %lu ms at chunk %lu", (unsigned long)ms, (unsigned long)chunk);
  }
  if (ms > _rdSlowest) _rdSlowest = ms;
  _rdCount++;
  _rdBytes += got;
  if (!ok) {
    _wake = false;
    return;
  }

  uint8_t* p = wr32(reply, addr);
  p = wr32(p, size);
  p = wr32(p, chunk);
  *p = 1;                                     // isReply
  sendReply(f[F_ORG], SD_READ, reply, sizeof(reply));
}

static void doWrite(const uint8_t* f, uint32_t total)
{
  if (total < F_DATA + 13 + SD_PAYLOAD_SIZE + 1 || !_path[0]) return;
  uint32_t addr = rd32(&f[F_DATA]);
  uint32_t size = rd32(&f[F_DATA + 4]);
  uint32_t chunk = rd32(&f[F_DATA + 8]);
  uint32_t n = chunkLen(addr, size, chunk);
  if (n == 0) {
    T2LOG("sd: write ignored, chunk %lu outside addr %lu size %lu", (unsigned long)chunk, (unsigned long)addr,
          (unsigned long)size);
    return;
  }

  uint32_t c0 = tango2Cycles();
  if (_wrCount == 0) _wrFirstMs = time_get_ms();
  if (!ensureOpen()) {
    _wake = false;
    return;
  }
  UINT wrote = 0;
  bool ok = seekTo(chunk) && f_write(&_file, &f[F_DATA + 13], n, &wrote) == FR_OK && wrote == n;
  uint32_t wrUs = (tango2Cycles() - c0) / T2_CYCLES_PER_US;
  _wrUsSum += wrUs;
  if (wrUs > _wrUsMax) _wrUsMax = wrUs;
  FRESULT closed = FR_OK;                      // the data is flushed at CLOSE
  if (ok) _filePos = chunk + wrote;
  else closed = closeFile();                   // unknown position now: the next request opens again
  // a file written by TBS Agent is thousands of 44-byte requests: log the first, one in 256 and the failures
  if (_wrCount == 0 || (_wrCount % 256) == 0 || !ok || closed != FR_OK)
    T2LOG("sd: write #%lu addr %lu size %lu chunk %lu n %lu -> %s, close %d (%lu us)", (unsigned long)_wrCount,
          (unsigned long)addr, (unsigned long)size, (unsigned long)chunk, (unsigned long)wrote,
          ok ? "ok" : "FAILED", (int)closed, (unsigned long)wrUs);
  _wrCount++;
  if (!ok || closed != FR_OK) {
    _wake = false;
    return;
  }

  uint8_t reply[4];
  wr32(reply, chunk);
  sendReply(f[F_ORG], SD_WRITE_ACK, reply, sizeof(reply));
}

// LIST (as FreedomTX, io/crsf/crossfire.cpp): request file_num[2] file_size[4] filename[51] (filename = directory).
// file_num == 0: reply the number of entries in file_num; file_num == n > 0: reply entry n (file_num, file_size,
// filename); file_num 0 and an empty name when there is no such entry. Only /CROSSFIRE and below.
static constexpr uint32_t SD_LIST_NAME_SIZE = 51;

static bool dirAllowed(const char* path)
{
  static const char root[] = "/CROSSFIRE";
  if (strncasecmp(path, root, sizeof(root) - 1) != 0) return false;
  char c = path[sizeof(root) - 1];
  if (c != 0 && c != '/') return false;
  return strstr(path, "..") == nullptr;
}

static void doList(const uint8_t* f, uint32_t total)
{
  if (total < F_DATA + 2 + 4 + SD_LIST_NAME_SIZE + 1) return;
  uint32_t want = ((uint32_t)f[F_DATA] << 8) | f[F_DATA + 1];
  char dir[SD_LIST_NAME_SIZE + 1];
  memcpy(dir, &f[F_DATA + 6], SD_LIST_NAME_SIZE);
  dir[SD_LIST_NAME_SIZE] = 0;

  uint32_t count = 0, size = 0;
  char name[SD_LIST_NAME_SIZE];
  memset(name, 0, sizeof(name));

  if (dirAllowed(dir)) {
    DIR d;
    FILINFO fno;
    if (f_opendir(&d, dir) == FR_OK) {
      while (f_readdir(&d, &fno) == FR_OK && fno.fname[0] != 0) {
        count++;
        if (want && count == want) {
          size = fno.fsize;
          strncpy(name, fno.fname, SD_LIST_NAME_SIZE - 1);
          break;
        }
      }
      f_closedir(&d);
    }
    if (want && count != want) count = 0;       // no such entry
  } else {
    T2LOG("sd: list REFUSED path '%s'", dir);
    count = 0;
  }
  T2LOG("sd: list '%s' want %lu -> %lu '%s' %lu", dir, (unsigned long)want, (unsigned long)count, name,
        (unsigned long)size);

  uint8_t reply[2 + 4 + SD_LIST_NAME_SIZE];
  reply[0] = count >> 8;
  reply[1] = count;
  wr32(&reply[2], size);
  memcpy(&reply[6], name, SD_LIST_NAME_SIZE);
  sendReply(f[F_ORG], SD_LIST, reply, sizeof(reply));
}

static bool handleRequest(const uint8_t* f, uint32_t total)
{
  if (total < F_DATA + 1 || f[2] != CRSF_TYPE_SD) return false;
  if (f[total - 1] != crc8(&f[2], total - 3)) {           // bad CRC: dropped, the blob is not woken
    T2LOG("sd: request dropped, bad CRC (total %lu)", (unsigned long)total);
    return false;
  }
  _wake = true;

  uint8_t sub = f[F_SUB];
  if (sub != SD_READ && sub != SD_WRITE)       // reads and writes are counted and summarised, see doRead()/doWrite()
    T2LOG("sd: request sub=%u total=%lu org=0x%02x", sub, (unsigned long)total, f[F_ORG]);

  if (sub == SD_MOUNT_STATUS) {
    uint8_t mounted = sdMounted() ? 1 : 0;
    sendReply(f[F_ORG], SD_MOUNT_STATUS, &mounted, 1);
    return true;
  }

  // The card belongs to the USB host while in mass storage mode: do nothing.
  if (!sdMounted() || _hold) {
    _fileOpen = false;                         // the volume is gone, the handle is void (crossfireSdCloseFile() runs first)
    T2LOG("sd: request sub=%u ignored, card %s", sub, _hold ? "handed over" : "not mounted");
    return sub != SD_READ && sub != SD_WRITE;  // as FreedomTX: a failed read or write does not wake the blob
  }

  switch (sub) {
    case SD_OPEN:
      doOpen(f, total);
      break;
    case SD_CLOSE:
      if (_rdCount) {
        [[maybe_unused]] uint32_t elapsed = time_get_ms() - _rdFirstMs;
        T2LOG("sd: close: %lu reads, %lu bytes, slowest %lu ms, %lu slower than %u ms", (unsigned long)_rdCount,
              (unsigned long)_rdBytes, (unsigned long)_rdSlowest, (unsigned long)_rdSlow, SD_READ_SLOW_MS);
        T2LOG("sd: close: reads took %lu ms in all, %lu us per request on average (seek %lu, max %lu), "
              "%lu us in the SD calls, the rest is waiting", (unsigned long)elapsed,
              (unsigned long)(elapsed * 1000u / _rdCount), (unsigned long)(_rdSeekUsSum / _rdCount),
              (unsigned long)_rdUsMax, (unsigned long)(_rdUsSum / _rdCount));
        _rdCount = _rdBytes = _rdSlowest = _rdSlow = _rdUsSum = _rdUsMax = _rdSeekUsSum = 0;
      }
      if (_wrCount) {
        [[maybe_unused]] uint32_t elapsed = time_get_ms() - _wrFirstMs;
        T2LOG("sd: close: %lu writes took %lu ms in all, %lu us per request on average, %lu us in the SD calls, max %lu",
              (unsigned long)_wrCount, (unsigned long)elapsed, (unsigned long)(elapsed * 1000u / _wrCount),
              (unsigned long)(_wrUsSum / _wrCount), (unsigned long)_wrUsMax);
        _wrCount = _wrUsSum = _wrUsMax = 0;
      }
      crossfireSdStatsLog();
      closeFile();
      T2LOG_FILE(_path);                      // show what the card holds now
      break;
    case SD_READ:
      doRead(f, total);
      break;
    case SD_WRITE:
      doWrite(f, total);
      break;
    case SD_LIST:
      doList(f, total);
      break;
    case SD_ERASE:
      if (total >= F_DATA + SD_PATH_SIZE + 1 && pathAllowed(&f[F_DATA])) {
        char path[SD_PATH_SIZE + 1];
        memcpy(path, &f[F_DATA], SD_PATH_SIZE);
        path[SD_PATH_SIZE] = 0;
        if (_fileOpen && strcasecmp(path, _path) == 0) closeFile();   // never delete an open file
        [[maybe_unused]] FRESULT fr = f_unlink(path);
        T2LOG("sd: erase '%s' -> FRESULT %d", path, (int)fr);
      } else {
        T2LOG("sd: erase refused");
      }
      break;
    default:
      T2LOG("sd: sub-command %u not handled", sub);
      break;
  }
  return _wake;
}

bool crossfireSdRequest(const uint8_t* f, uint32_t total)
{
  if (!_lockReady) return handleRequest(f, total);
  mutex_lock(&_lock);
  bool wake = handleRequest(f, total);
  mutex_unlock(&_lock);
  return wake;
}
