// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// A USB Power Delivery sink for a TCPCI port controller (the HUSB311),
// small enough to run from a UEFI runtime service that the OS polls.
//
// It does one job: when a PD source offers more than 5 V, ask for the best
// fixed supply up to 9 V 2 A (what the Vita Pro's device tree declares as
// its sink capability), and keep that contract alive by answering what the
// source sends. It also lets the partner make this end the USB host
// (DR_Swap), which is what a dock that charges and carries USB devices
// asks for. It speaks PD revision 2.0; a 3.0 source falls back to that.
//
// It does not source power, swap power roles or enter alternate modes.
//
// The engine only reads and writes TCPCI registers through the callbacks,
// so the same file is compiled into the host test (tests/pd-host).

#ifndef VITA_USB_PD_H_
#define VITA_USB_PD_H_

#include <Base.h>

// Limits of this board as a sink, from rk3576-rg-vita-pro.dts sink-pdos.
#define PD_SINK_MAX_MV      9000
#define PD_SINK_5V_MAX_MA   3000
#define PD_SINK_HV_MAX_MA   2000

#define PD_MAX_OBJECTS  7

typedef enum {
  PdOff,          // not attached as a sink, receiver off
  PdWaitCaps,     // receiver on, waiting for Source_Capabilities
  PdWaitAccept,   // Request sent
  PdWaitPsRdy,    // accepted, the source is changing its output
  PdReady         // explicit contract
} PD_STATE;

typedef struct _PD_PORT PD_PORT;

typedef struct {
  // TCPCI register access. FALSE on any bus error.
  BOOLEAN    (*Read)(
    VOID   *Context,
    UINT8  Register,
    UINT8  *Data,
    UINTN  Length
    );
  BOOLEAN    (*Write)(
    VOID         *Context,
    UINT8        Register,
    CONST UINT8  *Data,
    UINTN        Length
    );
  // The input is about to change to Millivolts: draw little until
  // Contract() is called (USB PD pSnkStdby).
  VOID       (*Transition)(
    VOID    *Context,
    UINT32  Millivolts
    );
  // An explicit contract is in force. Millivolts 0: it was lost, the
  // source is back at 5 V with Type-C current.
  VOID       (*Contract)(
    VOID    *Context,
    UINT32  Millivolts,
    UINT32  Milliamps
    );
  VOID       *Context;
} PD_HW;

struct _PD_PORT {
  PD_STATE    State;
  UINT8       TxId;            // MessageID of the next message sent
  UINT8       LastRxId;        // 0xFF: none yet
  UINT8       Pending;         // what the message in flight was (PD_PENDING_*)
  BOOLEAN     DataHost;        // this end is the DFP
  BOOLEAN     DrSwapAsked;     // this end asked once in this attachment
  BOOLEAN     DrSwapRefused;   // and the partner said no, or nothing: a plain charger
  BOOLEAN     Flipped;         // CC2 carries the signalling
  UINT8       RequestPosition; // object position asked for, 1-based
  UINT32      RequestMv;
  UINT32      RequestMa;
  UINT32      ContractMv;
  UINT32      ContractMa;
  UINT32      SourcePdo[PD_MAX_OBJECTS];
  UINT8       SourcePdos;
  UINT64      StateSinceMs;
  UINT64      SwapSinceMs;     // a DR_Swap of ours is unanswered since; 0: none
  UINT16      LastAlert;       // the ALERT register as PdService last read it, every bit
  UINT16      StaleTried;      // bits with no meaning here that were written to clear, once
  UINT8       RxReadFails;     // PdService calls in a row that could not read the message waiting
  BOOLEAN     Worked;          // the last PdService found a message or a result to act on
  // Counters, for the status the OS reads.
  UINT32      CapsSeen;
  UINT32      Requests;
  UINT32      Contracts;
  UINT32      Rejects;
  UINT32      HardResets;
  UINT32      HardResetsSent;
  UINT32      TxFailures;
  UINT32      BusErrors;
};

// Nothing here runs on a timer any more: a contract is in force, no
// message is in flight and this end has none left to send on its own.
// From now on only the source's next message (the ALERT line) needs
// PdService.
BOOLEAN
PdQuiet (
  IN CONST PD_PORT  *Port
  );

// The port now presents Rd and VBUS is there. Turns the receiver on.
BOOLEAN
PdAttach (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw,
  IN     BOOLEAN      Flipped,
  IN     UINT64       NowMs
  );

// Send Hard Reset: a source that stopped offering (its capabilities went
// unanswered while nothing here listened) starts over with VBUS off for
// about a second and then its capabilities. Keep calling PdService.
BOOLEAN
PdHardReset (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw,
  IN     UINT64       NowMs
  );

// Ask now for the USB host data role (PdService asks by itself, later,
// only when the source says it is dual-role). TRUE if the request went out;
// Port->DataHost changes when the partner accepts.
BOOLEAN
PdAskDataHost (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw
  );

// VBUS went away, or the port is leaving the sink role.
VOID
PdDetach (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw
  );

// Read the alerts and act on them. Call when the ALERT line is low, and
// every few hundred ms regardless for the timeouts.
VOID
PdService (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw,
  IN     UINT64       NowMs
  );

// The sink capabilities this end reports.
CONST UINT32 *
PdSinkCaps (
  OUT UINT32  *Count
  );

// Which fixed supply to ask for. Returns the 1-based position, 0 for none.
UINT8
PdChoose (
  IN  CONST UINT32  *Pdo,
  IN  UINTN         Count,
  OUT UINT32        *Millivolts,
  OUT UINT32        *Milliamps
  );

#endif
