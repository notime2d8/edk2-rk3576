// SPDX-License-Identifier: BSD-2-Clause-Patent

#ifndef VITA_USB_PORT_H
#define VITA_USB_PORT_H

#define VITA_USB_PORT_VARIABLE_NAME  L"VitaProUsbCPort"
#define VITA_USB_PORT_STOP_NAME      L"VitaProUsbCPortStop"
// The same stop when Windows is not switching off (a restart, sleep, the
// driver being replaced): the firmware keeps its note that Windows runs, so
// that the start after a restart is not taken for a charger start.
#define VITA_USB_PORT_STOP_ON_NAME   L"VitaProUsbCPortStopOn"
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

// A second name for the same port, read by a driver that can poll every
// few milliseconds. Reading it is what turns USB Power Delivery on: a
// source resets the link when its messages go unanswered for 30 ms, so
// the firmware only listens for them while it is polled this way.
#define VITA_USB_PD_VARIABLE_NAME  L"VitaProUsbCPortPd"
#define VITA_USB_PD_VERSION        2U

// States only this name reports. Poll fast (VITA_USB_PD_POLL_MS) in both,
// unless the flags below say otherwise.
#define VITA_USB_PORT_PD_WAIT  6U   // a charger is attached, listening for its offer
#define VITA_USB_PORT_PD_SINK  7U   // a Power Delivery contract is in force
#define VITA_USB_PD_POLL_MS    3U

#define VITA_USB_PD_FLAG_DATA_HOST  0x1U   // the partner made this end the USB host
#define VITA_USB_PD_FLAG_FLIPPED    0x2U   // signalling is on CC2
// DisplayPort Alt Mode, entered by the firmware as the 5 V source
// (UsbPdDpSrc.h). While DP_LIVE is set, poll fast: the port controller
// acknowledges the partner's next message only after the last was read.
#define VITA_USB_PD_FLAG_DP_LIVE    0x4U   // answering the partner
#define VITA_USB_PD_FLAG_DP         0x8U   // the partner is in DisplayPort mode
#define VITA_USB_PD_FLAG_DP_HPD     0x10U  // and has a monitor (HPD high)
#define VITA_USB_PD_FLAG_DP_STEP(f) (((f) >> 8) & 0xFU)   // PD_DP_STEP reached
// For a driver that takes the port controller's ALERT line (GPIO0_D1,
// active low) as an interrupt. QUIET: nothing in the firmware runs on a
// timer now, so a read on each falling edge of the line plus a slow one
// (once a second as a sink, VITA_USB_PD_QUIET_SOURCE_MS with a DisplayPort
// adapter) is enough. ALERT: the line was still low when the read
// returned, with more to do, and no new edge will come: read again at
// VITA_USB_PD_POLL_MS. HELD: the line is low for a reason the firmware
// could not act on, so it announces nothing: go by time alone
// (VITA_USB_PD_QUIET_NO_IRQ_MS while QUIET). Firmware without these flags
// sets none, and is polled fast as before.
#define VITA_USB_PD_FLAG_ALERT      0x20U
#define VITA_USB_PD_FLAG_QUIET      0x40U
#define VITA_USB_PD_FLAG_HELD       0x80U
#define VITA_USB_PD_QUIET_SINK_MS    1000U
#define VITA_USB_PD_QUIET_SOURCE_MS  250U
// QUIET without the interrupt: still inside the 24 ms a source waits for
// an answer, with the few milliseconds the answer itself takes.
#define VITA_USB_PD_QUIET_NO_IRQ_MS  15U

typedef struct {
  unsigned int    Version;
  unsigned int    State;
  unsigned int    Reason;
  unsigned int    BootCc;
  unsigned int    Refreshes;
  unsigned int    PdState;       // PD_STATE in UsbPd.h
  unsigned int    Millivolts;    // contract; 0 without one
  unsigned int    Milliamps;
  unsigned int    Flags;
  // Totals since the firmware started, over every attachment.
  unsigned int    CapsSeen;      // offers (Source_Capabilities) received
  unsigned int    Contracts;
  unsigned int    HardResets;    // received and sent
  unsigned int    TxFailures;
  unsigned int    BusErrors;
} VITA_USB_PD_STATUS;

// What the fast-poll name cost, as totals since the firmware started:
// read to check that the ALERT line rests high (AlertLow far below Reads).
#define VITA_USB_POLL_STATS_NAME     L"VitaProUsbCPortPoll"
#define VITA_USB_POLL_STATS_VERSION  1U

typedef struct {
  unsigned int    Version;
  unsigned int    Reads;         // reads of the fast-poll name
  unsigned int    AlertLow;      // of those, reads that found the ALERT line low
  unsigned int    FullChecks;    // reads that ran the whole port and charger check
  unsigned int    LeftLow;       // reads that returned with the line still low
  unsigned int    LastAlert;     // the ALERT register as last read (all 16 bits)
} VITA_USB_POLL_STATS;

// DisplayPort hot-plug (BatteryRuntimeDxe DpHotPlug.h), on unless the
// VitaProUsbcDpHotPlug variable (one byte, this GUID) was 0 at power-on.
// With it off the state name below is not found. Reading the state does
// nothing to the port: the display driver reads it once a second and
// starts over with the lanes whenever Generation moves.
#define VITA_USB_DP_HOT_PLUG_NAME  L"VitaProUsbcDpHotPlug"
#define VITA_USB_DP_STATE_NAME     L"VitaProUsbCDpState"
#define VITA_USB_DP_STATE_VERSION  1U

typedef struct {
  unsigned int      Version;
  unsigned int      Generation;    // moves whenever the firmware sets HPD high or low
  unsigned char     Ready;         // 1: lanes, AUX and SBU bias set for the screen attached, HPD high
  unsigned char     Cc;            // the side they are set for: 1 CC1, 2 CC2, 0 none
  unsigned char     PinName;       // 'C', 'D', 'E' or '-': the last mode entry's
  unsigned char     Step;          // PD_DP_STEP the last mode entry reached
  unsigned char     LastEvent;     // the last hot-plug trace entry (0xD5 to 0xD9)
  unsigned char     LastReason;    // and its Reason
  unsigned short    Reserved;
  unsigned int      Entries;       // mode entries tried under the OS
  unsigned int      PhyRebuilds;   // USBDP PHY brought up again for DisplayPort
} VITA_USB_DP_STATE;

#endif
