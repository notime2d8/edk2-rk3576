// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// DisplayPort Alt Mode on the Vita Pro's USB-C port. BatteryRuntimeDxe owns
// the port controller's bus after ExitBootServices, so it also does the
// Power Delivery side (UsbPdDpSrc.c) and keeps answering the partner while
// Windows polls it; the board library reaches it through this protocol
// from UsbHcd's ExitBootServices handler.

#ifndef VITA_USB_DP_H_
#define VITA_USB_DP_H_

#define VITA_USB_DP_PROTOCOL_GUID \
  { 0x6f0b7d7e, 0x53b4, 0x4b0d, { 0x9c, 0x61, 0x1f, 0x2a, 0x7d, 0x45, 0x8e, 0x12 } }

// 5 V from the charger's boost converter, as offered to the partner.
#define VITA_USB_DP_SOURCE_MA  900U

typedef struct {
  BOOLEAN    Configured;   // DP Configure acknowledged: the partner's mux is set
  BOOLEAN    Hpd;          // the partner's HPD_State
  CHAR8      PinName;      // 'C', 'D', 'E', or '-'
  UINT8      Step;         // PD_DP_STEP in UsbPdDpSrc.h: how far it got
  UINT8      Orientation;  // 0: as the caller knows it (this end supplies 5 V);
                           // 1 or 2: this end is the power sink, and the plug
                           // is on CC1 (normal) or CC2 (flipped)
} VITA_USB_DP_RESULT;

// Either this end supplies 5 V: the port must present Rp on the attached CC
// pin, with the orientation set in the controller. Vconn: the other pin
// showed Ra. Or the partner supplies VBUS (a dock or monitor that charges
// the handheld): the driver reads the orientation off CC itself, makes its
// contract as the sink and asks for the USB host data role first.
// Blocks for up to about four seconds when the partner does not answer.
typedef
EFI_STATUS
(EFIAPI *VITA_USB_DP_ENTER)(
  IN  BOOLEAN             Vconn,
  OUT VITA_USB_DP_RESULT  *Result
  );

typedef struct {
  VITA_USB_DP_ENTER    Enter;
} VITA_USB_DP_PROTOCOL;

#endif
