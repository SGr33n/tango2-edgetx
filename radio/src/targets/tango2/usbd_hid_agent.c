/*
 * Copyright (C) 2026 Sergio de Falco
 *   TBS Tango 2 port for EdgeTX
 *
 * Based on code from FreedomTX (TBS) - https://github.com/tbs-fpv/freedomtx
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * USB "Agent" HID class of the TBS Tango 2, see usbd_hid_agent.h. The descriptors reproduce FreedomTX's
 * (targets/tbs/usbd_hid_agent.c): one interface, vendor usage page 0xFF00, an interrupt IN and an interrupt OUT
 * endpoint of 64 bytes each, polled every 1 ms.
 */

#include "usbd_hid_agent.h"
#include "usbd_hid.h"
#include "usbd_ctlreq.h"
#include <string.h>

#define AGENT_EPIN_ADDR    0x81U
#define AGENT_EPOUT_ADDR   0x01U
#define AGENT_CFG_DESC_SIZ 41

// Implemented in agent_usb.cpp
bool tango2AgentUsbRx(const uint8_t* report, uint32_t len);   // false: no room for another report
void tango2AgentUsbTxDone(void);
void tango2AgentUsbReset(void);

extern USBD_HandleTypeDef hUsbDevice;

static uint8_t USBD_AGENT_Init(USBD_HandleTypeDef *pdev, uint8_t cfgidx);
static uint8_t USBD_AGENT_DeInit(USBD_HandleTypeDef *pdev, uint8_t cfgidx);
static uint8_t USBD_AGENT_Setup(USBD_HandleTypeDef *pdev, USBD_SetupReqTypedef *req);
static uint8_t USBD_AGENT_DataIn(USBD_HandleTypeDef *pdev, uint8_t epnum);
static uint8_t USBD_AGENT_DataOut(USBD_HandleTypeDef *pdev, uint8_t epnum);
static uint8_t *USBD_AGENT_GetCfgDesc(uint16_t *length);
static uint8_t *USBD_AGENT_GetDeviceQualifierDesc(uint16_t *length);

// Same report descriptor as FreedomTX (it is what TBS Agent has been tested against).
__ALIGN_BEGIN static const uint8_t AGENT_ReportDesc[] __ALIGN_END =
{
  0x06, 0x00, 0xFF,   // Usage Page = 0xFF00 (Vendor Defined Page 1)
  0x09, 0x01,         // Usage (Vendor Usage 1)
  0xA1, 0x01,         // Collection (Application)
  0x19, 0x01,         // Usage Minimum
  0x29, 0x40,         // Usage Maximum (64 input usages)
  0x15, 0x01,         // Logical Minimum
  0x25, 0x40,         // Logical Maximum
  0x75, 0x08,         // Report Size: 8 bits
  0x95, 0x40,         // Report Count: 64
  0x81, 0x00,         // Input (Data, Array, Abs)
  0x19, 0x01,         // Usage Minimum
  0x29, 0x40,         // Usage Maximum (64 output usages)
  0x91, 0x00,         // Output (Data, Array, Abs)
  0xC0                // End Collection
};

__ALIGN_BEGIN static uint8_t AGENT_CfgDesc[AGENT_CFG_DESC_SIZ] __ALIGN_END =
{
  0x09, USB_DESC_TYPE_CONFIGURATION, AGENT_CFG_DESC_SIZ, 0x00,
  0x01,                 // bNumInterfaces
  0x01,                 // bConfigurationValue
  0x00,                 // iConfiguration
  0xE0,                 // bmAttributes: self powered, remote wakeup as FreedomTX
  0x32,                 // MaxPower 100 mA
  /* Interface */
  0x09, USB_DESC_TYPE_INTERFACE,
  0x00,                 // bInterfaceNumber
  0x00,                 // bAlternateSetting
  0x02,                 // bNumEndpoints
  0x03,                 // HID
  0x00, 0x00,           // no boot subclass, no protocol
  0x00,                 // iInterface
  /* HID descriptor */
  0x09, HID_DESCRIPTOR_TYPE,
  0x11, 0x01,           // bcdHID 1.11
  0x00,                 // country
  0x01,                 // one class descriptor
  0x22,                 // report descriptor
  sizeof(AGENT_ReportDesc), 0x00,
  /* Endpoint IN */
  0x07, USB_DESC_TYPE_ENDPOINT, AGENT_EPIN_ADDR, 0x03, TANGO2_AGENT_PACKET, 0x00, 0x01,
  /* Endpoint OUT */
  0x07, USB_DESC_TYPE_ENDPOINT, AGENT_EPOUT_ADDR, 0x03, TANGO2_AGENT_PACKET, 0x00, 0x01,
};

__ALIGN_BEGIN static uint8_t AGENT_DeviceQualifierDesc[USB_LEN_DEV_QUALIFIER_DESC] __ALIGN_END =
{
  USB_LEN_DEV_QUALIFIER_DESC, USB_DESC_TYPE_DEVICE_QUALIFIER,
  0x00, 0x02, 0x00, 0x00, 0x00, 0x40, 0x01, 0x00,
};

USBD_ClassTypeDef USBD_AGENT =
{
  USBD_AGENT_Init,
  USBD_AGENT_DeInit,
  USBD_AGENT_Setup,
  NULL,                      /* EP0_TxSent */
  NULL,                      /* EP0_RxReady */
  USBD_AGENT_DataIn,
  USBD_AGENT_DataOut,
  NULL,                      /* SOF */
  NULL,
  NULL,
  USBD_AGENT_GetCfgDesc,     /* HS */
  USBD_AGENT_GetCfgDesc,     /* FS */
  USBD_AGENT_GetCfgDesc,     /* other speed */
  USBD_AGENT_GetDeviceQualifierDesc,
};

__ALIGN_BEGIN static uint8_t agentRxBuf[TANGO2_AGENT_PACKET] __ALIGN_END;
__ALIGN_BEGIN static uint8_t agentTxBuf[TANGO2_AGENT_PACKET] __ALIGN_END;
static volatile uint8_t agentReady;      // configured by the host
static volatile uint8_t agentTxBusy;
static volatile uint8_t agentRxStalled;  // OUT endpoint not armed: the ring in agent_usb.cpp was full
static uint8_t agentAlt, agentProtocol, agentIdle;

static uint8_t USBD_AGENT_Init(USBD_HandleTypeDef *pdev, uint8_t cfgidx)
{
  (void)cfgidx;
  pdev->ep_in[AGENT_EPIN_ADDR & 0xFU].bInterval = 1;
  pdev->ep_out[AGENT_EPOUT_ADDR & 0xFU].bInterval = 1;
  USBD_LL_OpenEP(pdev, AGENT_EPIN_ADDR, USBD_EP_TYPE_INTR, TANGO2_AGENT_PACKET);
  pdev->ep_in[AGENT_EPIN_ADDR & 0xFU].is_used = 1U;
  USBD_LL_OpenEP(pdev, AGENT_EPOUT_ADDR, USBD_EP_TYPE_INTR, TANGO2_AGENT_PACKET);
  pdev->ep_out[AGENT_EPOUT_ADDR & 0xFU].is_used = 1U;

  tango2AgentUsbReset();
  agentTxBusy = 0;
  agentRxStalled = 0;
  agentReady = 1;
  USBD_LL_PrepareReceive(pdev, AGENT_EPOUT_ADDR, agentRxBuf, TANGO2_AGENT_PACKET);
  return (uint8_t)USBD_OK;
}

static uint8_t USBD_AGENT_DeInit(USBD_HandleTypeDef *pdev, uint8_t cfgidx)
{
  (void)cfgidx;
  agentReady = 0;
  USBD_LL_CloseEP(pdev, AGENT_EPIN_ADDR);
  pdev->ep_in[AGENT_EPIN_ADDR & 0xFU].is_used = 0U;
  pdev->ep_in[AGENT_EPIN_ADDR & 0xFU].bInterval = 0U;
  USBD_LL_CloseEP(pdev, AGENT_EPOUT_ADDR);
  pdev->ep_out[AGENT_EPOUT_ADDR & 0xFU].is_used = 0U;
  pdev->ep_out[AGENT_EPOUT_ADDR & 0xFU].bInterval = 0U;
  tango2AgentUsbReset();
  return (uint8_t)USBD_OK;
}

static uint8_t USBD_AGENT_Setup(USBD_HandleTypeDef *pdev, USBD_SetupReqTypedef *req)
{
  uint16_t len = 0;
  const uint8_t *pbuf = NULL;
  uint16_t status_info = 0U;

  switch (req->bmRequest & USB_REQ_TYPE_MASK) {
    case USB_REQ_TYPE_CLASS:
      switch (req->bRequest) {
        case USBD_HID_REQ_SET_PROTOCOL:
          agentProtocol = (uint8_t)(req->wValue);
          break;
        case USBD_HID_REQ_GET_PROTOCOL:
          USBD_CtlSendData(pdev, &agentProtocol, 1U);
          break;
        case USBD_HID_REQ_SET_IDLE:
          agentIdle = (uint8_t)(req->wValue >> 8);
          break;
        case USBD_HID_REQ_GET_IDLE:
          USBD_CtlSendData(pdev, &agentIdle, 1U);
          break;
        default:
          USBD_CtlError(pdev, req);
          return (uint8_t)USBD_FAIL;
      }
      break;

    case USB_REQ_TYPE_STANDARD:
      switch (req->bRequest) {
        case USB_REQ_GET_STATUS:
          if (pdev->dev_state == USBD_STATE_CONFIGURED) {
            USBD_CtlSendData(pdev, (uint8_t *)&status_info, 2U);
          } else {
            USBD_CtlError(pdev, req);
            return (uint8_t)USBD_FAIL;
          }
          break;
        case USB_REQ_GET_DESCRIPTOR:
          if ((req->wValue >> 8) == HID_REPORT_DESC) {
            len = MIN(sizeof(AGENT_ReportDesc), req->wLength);
            pbuf = AGENT_ReportDesc;
          } else if ((req->wValue >> 8) == HID_DESCRIPTOR_TYPE) {
            pbuf = &AGENT_CfgDesc[18];          // the HID descriptor inside the configuration descriptor
            len = MIN(9U, req->wLength);
          } else {
            USBD_CtlError(pdev, req);
            return (uint8_t)USBD_FAIL;
          }
          USBD_CtlSendData(pdev, (uint8_t *)pbuf, len);
          break;
        case USB_REQ_GET_INTERFACE:
          if (pdev->dev_state == USBD_STATE_CONFIGURED) {
            USBD_CtlSendData(pdev, &agentAlt, 1U);
          } else {
            USBD_CtlError(pdev, req);
            return (uint8_t)USBD_FAIL;
          }
          break;
        case USB_REQ_SET_INTERFACE:
          if (pdev->dev_state == USBD_STATE_CONFIGURED) {
            agentAlt = (uint8_t)(req->wValue);
          } else {
            USBD_CtlError(pdev, req);
            return (uint8_t)USBD_FAIL;
          }
          break;
        case USB_REQ_CLEAR_FEATURE:
          break;
        default:
          USBD_CtlError(pdev, req);
          return (uint8_t)USBD_FAIL;
      }
      break;

    default:
      USBD_CtlError(pdev, req);
      return (uint8_t)USBD_FAIL;
  }
  return (uint8_t)USBD_OK;
}

static uint8_t USBD_AGENT_DataIn(USBD_HandleTypeDef *pdev, uint8_t epnum)
{
  (void)pdev; (void)epnum;
  agentTxBusy = 0;
  tango2AgentUsbTxDone();
  return (uint8_t)USBD_OK;
}

static uint8_t USBD_AGENT_DataOut(USBD_HandleTypeDef *pdev, uint8_t epnum)
{
  uint32_t n = USBD_LL_GetRxDataSize(pdev, epnum);
  if (n > TANGO2_AGENT_PACKET) n = TANGO2_AGENT_PACKET;
  if (tango2AgentUsbRx(agentRxBuf, n)) {
    USBD_LL_PrepareReceive(pdev, AGENT_EPOUT_ADDR, agentRxBuf, TANGO2_AGENT_PACKET);
  } else {
    agentRxStalled = 1;                     // NAK until agent_usb.cpp has emptied its ring
  }
  return (uint8_t)USBD_OK;
}

static uint8_t *USBD_AGENT_GetCfgDesc(uint16_t *length)
{
  *length = (uint16_t)sizeof(AGENT_CfgDesc);
  return AGENT_CfgDesc;
}

static uint8_t *USBD_AGENT_GetDeviceQualifierDesc(uint16_t *length)
{
  *length = (uint16_t)sizeof(AGENT_DeviceQualifierDesc);
  return AGENT_DeviceQualifierDesc;
}

// Called from the USB interrupt (DataIn) and from the menus task, always with the interrupts masked
// by the caller (agent_usb.cpp), so the busy flag needs no further protection.
bool tango2AgentHidSend(const uint8_t* report)
{
  if (!agentReady || agentTxBusy || hUsbDevice.dev_state != USBD_STATE_CONFIGURED) return false;
  memcpy(agentTxBuf, report, TANGO2_AGENT_PACKET);
  agentTxBusy = 1;
  if (USBD_LL_Transmit(&hUsbDevice, AGENT_EPIN_ADDR, agentTxBuf, TANGO2_AGENT_PACKET) != USBD_OK) {
    agentTxBusy = 0;
    return false;
  }
  return true;
}

void tango2AgentHidRearm(void)
{
  uint32_t primask = __get_PRIMASK();
  __disable_irq();
  if (agentReady && agentRxStalled) {
    agentRxStalled = 0;
    USBD_LL_PrepareReceive(&hUsbDevice, AGENT_EPOUT_ADDR, agentRxBuf, TANGO2_AGENT_PACKET);
  }
  if (!primask) __enable_irq();
}
