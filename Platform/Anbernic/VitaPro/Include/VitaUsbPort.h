// SPDX-License-Identifier: BSD-2-Clause-Patent

#ifndef VITA_USB_PORT_H
#define VITA_USB_PORT_H

#define VITA_USB_PORT_VARIABLE_NAME  L"VitaProUsbCPort"
#define VITA_USB_PORT_STOP_NAME      L"VitaProUsbCPortStop"
#define VITA_USB_PORT_VARIABLE_GUID  { 0x3cd950e1, 0x0d53, 0x49d8, { 0xab, 0x2c, 0xe8, 0x61, 0x4b, 0x15, 0x79, 0xcf } }
#define VITA_USB_PORT_VERSION        1U

#define VITA_USB_PORT_UNAVAILABLE  0U
#define VITA_USB_PORT_SINK         1U
#define VITA_USB_PORT_WAIT_RD      2U
#define VITA_USB_PORT_QUALIFY      3U
#define VITA_USB_PORT_VERIFY       4U
#define VITA_USB_PORT_SOURCE       5U

#define VITA_USB_PORT_OK            0U
#define VITA_USB_PORT_CC_CHANGED    1U
#define VITA_USB_PORT_VBUS_LOST     2U
#define VITA_USB_PORT_WATCHDOG      3U
#define VITA_USB_PORT_IO_ERROR      4U
#define VITA_USB_PORT_EXTERNAL_VBUS 5U
#define VITA_USB_PORT_WRONG_CC      6U
#define VITA_USB_PORT_STOPPED       7U
#define VITA_USB_PORT_BOOST_FAULT   8U

typedef struct {
  unsigned int    Version;
  unsigned int    State;
  unsigned int    Reason;
  unsigned int    BootCc;
  unsigned int    Refreshes;
} VITA_USB_PORT_STATUS;

#endif
