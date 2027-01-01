// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// DisplayPort Alt Mode on the Vita Pro's USB-C port, with this end as the
// 5 V source and USB host: what a USB-C to HDMI or DisplayPort adapter, or
// a monitor that does not power the handheld, needs before it shows a
// picture. The port controller is a TCPCI one (the HUSB311).
//
// Two parts:
//
//   PdDpEnter    once, blocking, from UsbHcd's ExitBootServices handler:
//                a Power Delivery contract as a source, then Discover
//                Identity, SVIDs and Modes, Enter Mode, DP Status Update
//                and DP Configure.
//   PdDpService  afterwards, whenever the OS polls the port: read what the
//                partner sent and answer it. A TCPCI controller holds one
//                received message and acknowledges no further one until
//                that one is read, so without this the partner would reset
//                the link at its second message (an HPD Attention is one).
//
// The sequence and the answers are Rk3576Fusb302Pd.c's (itself mainline
// tcpm.c and altmodes/displayport.c cut down to one path); only the
// transport differs. The message arithmetic is that library's UsbPdDp.h.
// The engine only touches TCPCI registers through the callbacks, so the
// same file is compiled into the host test (tests/pd-host).
//
// A dock or monitor that powers the handheld is the other case: there the
// sink engine (UsbPd.c) makes the contract and takes the USB host data
// role, and PdDpEnterAsSink only runs the mode's messages in between.
//
// Not done: Power Delivery 3.0, cable discovery, role swaps (rejected).
//
// THIS FILE HAS NOT BEEN RUN ON HARDWARE.

#ifndef VITA_USB_PD_DP_SRC_H_
#define VITA_USB_PD_DP_SRC_H_

#include <Base.h>

typedef enum {
  PdDpStepNone = 0,     // not tried, or the controller did not answer
  PdDpStepPdInit,       // receiver on, no explicit contract
  PdDpStepContract,     // Source_Capabilities, Request, Accept, PS_RDY
  PdDpStepIdentity,     // Discover Identity acknowledged, modal operation
  PdDpStepSvid,         // 0xFF01 among the partner's SVIDs
  PdDpStepModes,        // a DisplayPort mode with pins C, D or E
  PdDpStepEntered,      // Enter Mode acknowledged
  PdDpStepStatus,       // DP Status Update acknowledged
  PdDpStepConfigured    // DP Configure acknowledged: the partner's mux is set
} PD_DP_STEP;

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
  UINT64     (*NowUs)(
    VOID  *Context
    );
  VOID       (*DelayUs)(
    VOID    *Context,
    UINT32  Microseconds
    );
  // The 5 V output off (returns once VBUS has run down) or on. May be NULL:
  // then a partner that gave up on Power Delivery before PdDpEnter ran is
  // not started again.
  VOID       (*VbusSet)(
    VOID     *Context,
    BOOLEAN  On
    );
  VOID       *Context;
  // How long to wait for HPD after DP Configure when the Status ACK said
  // low. 0: T_HPD_WAIT (2 s). The runtime re-entry passes a short wait: an
  // HPD that comes later arrives as an Attention, which PdDpService takes.
  UINT32     HpdWaitUs;
  // Source_Capabilities sent before giving up on a partner that never
  // asks for power. 0: CAPS_TRIES (10, about 1.6 s with no answer); a
  // partner that acknowledges none of them gets CAPS_TRIES_SILENT. The
  // hot-plug entry under the OS passes fewer: it runs for every device
  // plugged in, and a USB stick never answers.
  UINT32     CapsTries;
} PD_DP_HW;

typedef struct {
  BOOLEAN       Live;         // the receiver is on (a contract was made): PdDpService has work
  BOOLEAN       Contract;
  BOOLEAN       Configured;   // Step == PdDpStepConfigured
  BOOLEAN       Hpd;          // HPD_State from DP Status or an Attention
  BOOLEAN       Vconn;
  BOOLEAN       VbusCycled;
  BOOLEAN       SinkRole;     // this end is the power sink (PdDpEnterAsSink)
  PD_DP_STEP    Step;
  CHAR8         PinName;      // 'C', 'D', 'E', or '-'
  UINT8         TxId;         // MessageID of the next message sent
  INT8          RxId;         // -1: none yet
  UINT32        Pdo;          // the one 5 V supply offered
  UINT32        CapsSent;
  UINT32        IdHeader;     // Discover Identity's ID header VDO
  UINT32        ModeVdo;      // the DisplayPort capabilities VDO used
  UINT32        StatusVdo;    // the partner's last DP Status
  UINT32        ConfigVdo;    // what DP Configure asked for
  // Counters, for the status the OS reads.
  UINT32        Attentions;
  UINT32        Received;
  UINT32        SoftResets;
  UINT32        HardResets;
  UINT32        TxFailures;
  UINT32        BusErrors;
  UINT16        LastAlert;    // the ALERT register as last read, every bit
} PD_DP_PORT;

// Negotiate and enter the mode. The port must already present Rp on the
// attached CC pin with the plug orientation set in TCPC_CTRL, and 5 V on
// VBUS. Takes about two seconds when the partner does not answer.
// Vconn: the other CC pin showed Ra (a powered cable or adapter).
// Milliamps: what the 5 V supply is offered at.
VOID
PdDpEnter (
  IN OUT PD_DP_PORT      *Port,
  IN     CONST PD_DP_HW  *Hw,
  IN     BOOLEAN         Vconn,
  IN     UINT32          Milliamps
  );

// The same mode entry when this end is the power sink and the sink engine
// (UsbPd.c) already holds a contract and the USB host data role. Only the
// mode's messages are exchanged; the receiver stays as that engine set it
// up, and Port->Live stays FALSE (that engine reads what comes later).
// TxId and RxId (0xFF: none yet) are that engine's MessageID counters,
// taken over and handed back. SinkCap is what Get_Sink_Cap is answered
// with meanwhile. Afterwards, Port->Contract FALSE or Port->HardResets
// nonzero means the partner started the contract over: the sink engine
// has to begin again.
VOID
PdDpEnterAsSink (
  IN OUT PD_DP_PORT      *Port,
  IN     CONST PD_DP_HW  *Hw,
  IN OUT UINT8           *TxId,
  IN OUT UINT8           *RxId,
  IN     CONST UINT32    *SinkCap,
  IN     UINT32          SinkCaps
  );

// Answer what the partner sent since the last call. Short: at most a few
// messages, and no wait longer than the 30 ms a source takes between
// Accept and PS_RDY. Call when the ALERT line is low.
VOID
PdDpService (
  IN OUT PD_DP_PORT      *Port,
  IN     CONST PD_DP_HW  *Hw
  );

// The port is leaving the source role: receiver and VCONN off.
VOID
PdDpStop (
  IN OUT PD_DP_PORT      *Port,
  IN     CONST PD_DP_HW  *Hw
  );

CONST CHAR8 *
PdDpStepName (
  IN PD_DP_STEP  Step
  );

#endif
