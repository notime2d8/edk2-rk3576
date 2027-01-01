// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// USB Power Delivery sink over TCPCI. See UsbPd.h.

#include "UsbPd.h"

// TCPCI registers (USB Type-C Port Controller Interface, revision 1.0).
#define TCPC_ALERT            0x10
#define TCPC_ALERT_MASK       0x12
#define TCPC_TCPC_CTRL        0x19
#define TCPC_MSG_HDR_INFO     0x2E
#define TCPC_RX_DETECT        0x2F
#define TCPC_RX_BYTE_CNT      0x30    // then the frame type at 0x31
#define TCPC_RX_HDR           0x32
#define TCPC_RX_DATA          0x34
#define TCPC_TRANSMIT         0x50
#define TCPC_TX_BYTE_CNT      0x51
#define TCPC_TX_HDR           0x52
#define TCPC_TX_DATA          0x54

#define ALERT_RX_OVERFLOW     0x0400
#define ALERT_TX_SUCCESS      0x0040
#define ALERT_TX_DISCARDED    0x0020
#define ALERT_TX_FAILED       0x0010
#define ALERT_RX_HARD_RESET   0x0008
#define ALERT_RX_STATUS       0x0004
#define ALERT_PD              (ALERT_RX_OVERFLOW | ALERT_TX_SUCCESS | ALERT_TX_DISCARDED | \
                               ALERT_TX_FAILED | ALERT_RX_HARD_RESET | ALERT_RX_STATUS)

#define CTRL_ORIENTATION      0x01
#define HDR_INFO_REV20        0x02    // bits 2:1 = 01
#define HDR_INFO_DATA_HOST    0x08
#define RX_DETECT_SOP         0x01
#define RX_DETECT_HARD_RESET  0x20
#define TRANSMIT_SOP_3_RETRY  0x30
#define TRANSMIT_HARD_RESET   0x35    // type 5, with the retry count Linux writes

// PD message types.
#define CTRL_GOODCRC          1
#define CTRL_ACCEPT           3
#define CTRL_REJECT           4
#define CTRL_PS_RDY           6
#define CTRL_GET_SOURCE_CAP   7
#define CTRL_GET_SINK_CAP     8
#define CTRL_DR_SWAP          9
#define CTRL_NOT_SUPPORTED    16
#define CTRL_PR_SWAP          10
#define CTRL_VCONN_SWAP       11
#define CTRL_WAIT             12
#define CTRL_SOFT_RESET       13
#define DATA_SOURCE_CAP       1
#define DATA_REQUEST          2
#define DATA_SINK_CAP         4

#define HDR_REV20             (1U << 6)
#define HDR_DATA_HOST         (1U << 5)

// Fixed supply PDO fields.
#define PDO_IS_FIXED(Pdo)     (((Pdo) >> 30) == 0)
#define PDO_MV(Pdo)           ((((Pdo) >> 10) & 0x3FF) * 50)
#define PDO_MA(Pdo)           (((Pdo) & 0x3FF) * 10)
#define PDO_DUAL_ROLE_DATA    (1U << 25)
#define PDO_USB_COMM          (1U << 26)
#define PDO_FIXED(Mv, Ma)     ((((UINT32)(Mv) / 50) << 10) | ((UINT32)(Ma) / 10))

#define RDO_USB_COMM          (1U << 25)
#define RDO_NO_SUSPEND        (1U << 24)

#define PD_PENDING_NONE       0
#define PD_PENDING_REQUEST    1
#define PD_PENDING_DR_SWAP    2   // this end asked
#define PD_PENDING_DR_ACCEPT  3   // this end accepted the partner's
#define PD_PENDING_OTHER      4
#define PD_PENDING_HARD_RESET 5   // this end sent Hard Reset

// tSenderResponse is 30 ms; the source resets well before these expire.
#define PD_ACCEPT_TIMEOUT_MS  500
#define PD_PS_RDY_TIMEOUT_MS  1000
#define PD_SWAP_TIMEOUT_MS    500
// A message that could not be read stays in the port controller for the next
// PdService, this often. The partner has its GoodCRC and does not repeat it.
#define PD_RX_READ_TRIES      3
// Ask for the host data role this long after the contract, unless the
// partner asked first.
#define PD_DR_SWAP_DELAY_MS   300

STATIC
BOOLEAN
Write8 (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw,
  IN     UINT8        Register,
  IN     UINT8        Value
  )
{
  if (!Hw->Write (Hw->Context, Register, &Value, 1)) {
    Port->BusErrors++;
    return FALSE;
  }

  return TRUE;
}

STATIC
BOOLEAN
Write16 (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw,
  IN     UINT8        Register,
  IN     UINT16       Value
  )
{
  UINT8  Data[2];

  Data[0] = (UINT8)Value;
  Data[1] = (UINT8)(Value >> 8);
  if (!Hw->Write (Hw->Context, Register, Data, sizeof (Data))) {
    Port->BusErrors++;
    return FALSE;
  }

  return TRUE;
}

STATIC
VOID
SetState (
  IN OUT PD_PORT   *Port,
  IN     PD_STATE  State,
  IN     UINT64    NowMs
  )
{
  Port->State        = State;
  Port->StateSinceMs = NowMs;
}

// The header bits the port controller puts in its own GoodCRC.
STATIC
BOOLEAN
WriteHeaderInfo (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw
  )
{
  return Write8 (Port, Hw, TCPC_MSG_HDR_INFO, HDR_INFO_REV20 | (Port->DataHost ? HDR_INFO_DATA_HOST : 0));
}

STATIC
BOOLEAN
Send (
  IN OUT PD_PORT       *Port,
  IN     CONST PD_HW   *Hw,
  IN     UINT8         Type,
  IN     CONST UINT32  *Object,
  IN     UINTN         Objects,
  IN     UINT8         Pending
  )
{
  UINT8   Data[PD_MAX_OBJECTS * 4];
  UINT16  Header;
  UINTN   Index;

  if (Objects > PD_MAX_OBJECTS) {
    return FALSE;
  }

  // A sink: the power role bit stays 0.
  Header = (UINT16)(Type | HDR_REV20 | (Port->DataHost ? HDR_DATA_HOST : 0) |
                    ((UINT16)(Port->TxId & 7) << 9) | ((UINT16)Objects << 12));
  for (Index = 0; Index < Objects; Index++) {
    Data[Index * 4]     = (UINT8)Object[Index];
    Data[Index * 4 + 1] = (UINT8)(Object[Index] >> 8);
    Data[Index * 4 + 2] = (UINT8)(Object[Index] >> 16);
    Data[Index * 4 + 3] = (UINT8)(Object[Index] >> 24);
  }

  // Register by register, in the order the Linux TCPCI driver uses with
  // this controller: count, header, objects, then the transmit command.
  if (!Write8 (Port, Hw, TCPC_TX_BYTE_CNT, (UINT8)(2 + Objects * 4)) ||
      !Write16 (Port, Hw, TCPC_TX_HDR, Header))
  {
    return FALSE;
  }

  if ((Objects != 0) && !Hw->Write (Hw->Context, TCPC_TX_DATA, Data, Objects * 4)) {
    Port->BusErrors++;
    return FALSE;
  }

  if (!Write8 (Port, Hw, TCPC_TRANSMIT, TRANSMIT_SOP_3_RETRY)) {
    return FALSE;
  }

  Port->Pending = Pending;
  return TRUE;
}

UINT8
PdChoose (
  IN  CONST UINT32  *Pdo,
  IN  UINTN         Count,
  OUT UINT32        *Millivolts,
  OUT UINT32        *Milliamps
  )
{
  UINTN   Index;
  UINT8   Best;
  UINT32  BestMw;
  UINT32  Mv;
  UINT32  Ma;
  UINT32  Limit;
  UINT32  Mw;

  Best   = 0;
  BestMw = 0;
  for (Index = 0; Index < Count && Index < PD_MAX_OBJECTS; Index++) {
    if (!PDO_IS_FIXED (Pdo[Index])) {
      continue;
    }

    Mv = PDO_MV (Pdo[Index]);
    Ma = PDO_MA (Pdo[Index]);
    if ((Mv < 4750) || (Mv > PD_SINK_MAX_MV) || (Ma == 0)) {
      continue;
    }

    Limit = (Mv <= 5250) ? PD_SINK_5V_MAX_MA : PD_SINK_HV_MAX_MA;
    Ma    = MIN (Ma, Limit);
    Mw    = Mv * Ma / 1000;
    // The most power. A higher voltage has to beat the best so far by 5%:
    // a 15 W source's 9 V 1.67 A is no gain over its 5 V 3 A.
    if ((UINT64)Mw * 100 > (UINT64)BestMw * 105) {
      BestMw      = Mw;
      Best        = (UINT8)(Index + 1);
      *Millivolts = Mv;
      *Milliamps  = Ma;
    }
  }

  return Best;
}

STATIC
VOID
SendRequest (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw,
  IN     UINT64       NowMs
  )
{
  UINT32  Rdo;
  UINT32  Mv;
  UINT32  Ma;
  UINT8   Position;

  Position = PdChoose (Port->SourcePdo, Port->SourcePdos, &Mv, &Ma);
  if (Position == 0) {
    return;
  }

  // Stand by before the voltage moves, whichever way.
  if (Mv != ((Port->ContractMv != 0) ? Port->ContractMv : 5000)) {
    Hw->Transition (Hw->Context, Mv);
  }

  Rdo = ((UINT32)Position << 28) | RDO_USB_COMM | RDO_NO_SUSPEND | ((Ma / 10) << 10) | (Ma / 10);
  if (Send (Port, Hw, DATA_REQUEST, &Rdo, 1, PD_PENDING_REQUEST)) {
    Port->RequestPosition = Position;
    Port->RequestMv       = Mv;
    Port->RequestMa       = Ma;
    Port->Requests++;
    SetState (Port, PdWaitAccept, NowMs);
  }
}

STATIC
VOID
ContractLost (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw
  )
{
  // Between Accept and PS_RDY the input is already set for the change, also
  // before a first contract.
  if ((Port->ContractMv != 0) || (Port->State == PdWaitPsRdy)) {
    Port->ContractMv = 0;
    Port->ContractMa = 0;
    Hw->Contract (Hw->Context, 0, 0);
  }
}

// The waiting message could not be read: the ALERT bits to leave set, so that
// the next PdService reads it again; none after PD_RX_READ_TRIES.
STATIC
UINT16
RxUnread (
  IN OUT PD_PORT  *Port
  )
{
  Port->BusErrors++;
  if (++Port->RxReadFails < PD_RX_READ_TRIES) {
    return ALERT_RX_STATUS;
  }

  Port->RxReadFails = 0;
  return 0;
}

// A reset of the protocol layer on both ends: counters back to zero.
STATIC
VOID
ResetProtocol (
  IN OUT PD_PORT  *Port
  )
{
  Port->TxId        = 0;
  Port->LastRxId    = 0xFF;
  Port->Pending     = PD_PENDING_NONE;
  Port->RxReadFails = 0;
}

// What this end says it can take: Get_Sink_Cap's answer.
STATIC CONST UINT32  SinkCaps[] = {
  PDO_FIXED (5000, PD_SINK_5V_MAX_MA) | PDO_USB_COMM | PDO_DUAL_ROLE_DATA,
  PDO_FIXED (PD_SINK_MAX_MV, PD_SINK_HV_MAX_MA)
};

CONST UINT32 *
PdSinkCaps (
  OUT UINT32  *Count
  )
{
  *Count = ARRAY_SIZE (SinkCaps);
  return SinkCaps;
}

STATIC
VOID
Received (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw,
  IN     UINT16       Header,
  IN     CONST UINT8  *Data,
  IN     UINT64       NowMs
  )
{
  UINT8  Type    = Header & 0x1F;
  UINT8  Objects = (Header >> 12) & 7;
  UINT8  Id      = (Header >> 9) & 7;
  UINTN  Index;

  // Extended messages are PD 3.0 only; this end said 2.0.
  if ((Header & 0x8000) != 0) {
    return;
  }

  if ((Objects == 0) && (Type == CTRL_GOODCRC)) {
    return;
  }

  if ((Objects == 0) && (Type == CTRL_SOFT_RESET)) {
    ResetProtocol (Port);
    Port->LastRxId = Id;
    if (Send (Port, Hw, CTRL_ACCEPT, NULL, 0, PD_PENDING_OTHER)) {
      // The source sends its capabilities again; the contract stands
      // until then.
      SetState (Port, PdWaitCaps, NowMs);
    }

    return;
  }

  // A retransmission the port controller already acknowledged.
  if (Id == Port->LastRxId) {
    return;
  }

  Port->LastRxId = Id;

  if (Objects != 0) {
    if (Type == DATA_SOURCE_CAP) {
      Port->SourcePdos = Objects;
      for (Index = 0; Index < Objects; Index++) {
        Port->SourcePdo[Index] = (UINT32)Data[Index * 4] | ((UINT32)Data[Index * 4 + 1] << 8) |
                                 ((UINT32)Data[Index * 4 + 2] << 16) | ((UINT32)Data[Index * 4 + 3] << 24);
      }

      Port->CapsSeen++;
      SendRequest (Port, Hw, NowMs);
    }

    // Vendor-defined and other data messages: no answer. A partner that
    // probes for alternate modes times out and carries on.
    return;
  }

  switch (Type) {
    case CTRL_ACCEPT:
      if (Port->State == PdWaitAccept) {
        SetState (Port, PdWaitPsRdy, NowMs);
      } else if (Port->Pending == PD_PENDING_DR_SWAP) {
        Port->DataHost = !Port->DataHost;
        Port->Pending  = PD_PENDING_NONE;
        WriteHeaderInfo (Port, Hw);
      }

      break;

    case CTRL_REJECT:
    case CTRL_WAIT:
    case CTRL_NOT_SUPPORTED:
      if (Port->State == PdWaitAccept) {
        Port->Rejects++;
        // Refused: an earlier contract stays, otherwise 5 V Type-C current.
        if (Port->ContractMv != 0) {
          Hw->Contract (Hw->Context, Port->ContractMv, Port->ContractMa);
          SetState (Port, PdReady, NowMs);
        } else {
          Hw->Contract (Hw->Context, 0, 0);
          SetState (Port, PdWaitCaps, NowMs);
        }
      } else if (Port->Pending == PD_PENDING_DR_SWAP) {
        Port->Pending       = PD_PENDING_NONE;
        Port->DrSwapRefused = (BOOLEAN)(Type != CTRL_WAIT);
      }

      break;

    case CTRL_PS_RDY:
      if (Port->State == PdWaitPsRdy) {
        Port->ContractMv = Port->RequestMv;
        Port->ContractMa = Port->RequestMa;
        Port->Contracts++;
        Hw->Contract (Hw->Context, Port->ContractMv, Port->ContractMa);
        SetState (Port, PdReady, NowMs);
      }

      break;

    case CTRL_GET_SINK_CAP:
      Send (Port, Hw, DATA_SINK_CAP, SinkCaps, ARRAY_SIZE (SinkCaps), PD_PENDING_OTHER);
      break;

    case CTRL_DR_SWAP:
      // Either direction is fine: USB data on this port is host only, and
      // the role here only labels the messages.
      if (Port->State == PdReady) {
        Send (Port, Hw, CTRL_ACCEPT, NULL, 0, PD_PENDING_DR_ACCEPT);
      } else {
        Send (Port, Hw, CTRL_WAIT, NULL, 0, PD_PENDING_OTHER);
      }

      break;

    case CTRL_GET_SOURCE_CAP:
    case CTRL_PR_SWAP:
    case CTRL_VCONN_SWAP:
      Send (Port, Hw, CTRL_REJECT, NULL, 0, PD_PENDING_OTHER);
      break;

    default:
      // GotoMin, Ping and anything newer: nothing to do.
      break;
  }
}

BOOLEAN
PdQuiet (
  IN CONST PD_PORT  *Port
  )
{
  if ((Port->State != PdReady) || (Port->Pending != PD_PENDING_NONE)) {
    return FALSE;
  }

  // The DR_Swap PdService sends to a dock, PD_DR_SWAP_DELAY_MS into the
  // contract, is still to come.
  return Port->DataHost || Port->DrSwapAsked || (Port->SourcePdos == 0) ||
         ((Port->SourcePdo[0] & PDO_DUAL_ROLE_DATA) == 0);
}

BOOLEAN
PdAttach (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw,
  IN     BOOLEAN      Flipped,
  IN     UINT64       NowMs
  )
{
  UINT8  Control;

  ResetProtocol (Port);
  Port->DataHost    = FALSE;
  Port->DrSwapAsked   = FALSE;
  Port->DrSwapRefused = FALSE;
  Port->Flipped     = Flipped;
  Port->SourcePdos  = 0;
  Port->ContractMv  = 0;
  Port->ContractMa  = 0;

  if (!Hw->Read (Hw->Context, TCPC_TCPC_CTRL, &Control, 1)) {
    Port->BusErrors++;
    return FALSE;
  }

  Control = (UINT8)((Control & ~CTRL_ORIENTATION) | (Flipped ? CTRL_ORIENTATION : 0));
  if (!Write8 (Port, Hw, TCPC_TCPC_CTRL, Control) ||
      !WriteHeaderInfo (Port, Hw) ||
      !Write16 (Port, Hw, TCPC_ALERT, ALERT_PD) ||
      !Write16 (Port, Hw, TCPC_ALERT_MASK, ALERT_PD) ||
      !Write8 (Port, Hw, TCPC_RX_DETECT, RX_DETECT_SOP | RX_DETECT_HARD_RESET))
  {
    return FALSE;
  }

  SetState (Port, PdWaitCaps, NowMs);
  return TRUE;
}

BOOLEAN
PdHardReset (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw,
  IN     UINT64       NowMs
  )
{
  if (Port->State == PdOff) {
    return FALSE;
  }

  ContractLost (Port, Hw);
  ResetProtocol (Port);
  Port->DataHost    = FALSE;
  Port->DrSwapAsked   = FALSE;
  Port->DrSwapRefused = FALSE;
  Port->SourcePdos  = 0;
  if (!Write8 (Port, Hw, TCPC_TRANSMIT, TRANSMIT_HARD_RESET)) {
    return FALSE;
  }

  Port->Pending = PD_PENDING_HARD_RESET;
  Port->HardResetsSent++;
  SetState (Port, PdWaitCaps, NowMs);
  return TRUE;
}

BOOLEAN
PdAskDataHost (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw
  )
{
  if ((Port->State != PdReady) || Port->DataHost || (Port->Pending != PD_PENDING_NONE)) {
    return FALSE;
  }

  Port->DrSwapAsked   = TRUE;
  Port->DrSwapRefused = FALSE;
  return Send (Port, Hw, CTRL_DR_SWAP, NULL, 0, PD_PENDING_DR_SWAP);
}

VOID
PdDetach (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw
  )
{
  if (Port->State == PdOff) {
    return;
  }

  Write8 (Port, Hw, TCPC_RX_DETECT, 0);
  Write16 (Port, Hw, TCPC_ALERT_MASK, 0);
  Write16 (Port, Hw, TCPC_ALERT, ALERT_PD);
  ContractLost (Port, Hw);
  Port->State = PdOff;
}

VOID
PdService (
  IN OUT PD_PORT      *Port,
  IN     CONST PD_HW  *Hw,
  IN     UINT64       NowMs
  )
{
  UINT8   Raw[2];
  UINT8   Head[2];
  UINT8   Data[PD_MAX_OBJECTS * 4];
  UINT16  Alert;
  UINT16  Stale;
  UINT16  Header;
  UINTN   Objects;
  UINT8   Pending;

  if (Port->State == PdOff) {
    return;
  }

  if (!Hw->Read (Hw->Context, TCPC_ALERT, Raw, sizeof (Raw))) {
    Port->BusErrors++;
    return;
  }

  Alert           = (UINT16)(Raw[0] | ((UINT16)Raw[1] << 8));
  Port->LastAlert = Alert;
  // Bits with no meaning here: the ones this engine does not use (CC,
  // power and fault status changes, masked from the ALERT line), and a
  // transmit result when nothing was sent. Written to clear once, and
  // then left alone if they stay: under Windows the line read low on
  // every poll with a contract in force (December 21, 2026), and a bit
  // that will not clear must not cost a write, or a wrong MessageID, on
  // every poll.
  Stale = Alert & (UINT16) ~ALERT_PD;
  if (Port->Pending == PD_PENDING_NONE) {
    Stale |= Alert & (ALERT_TX_SUCCESS | ALERT_TX_DISCARDED | ALERT_TX_FAILED);
  }

  if (Stale == 0) {
    Port->StaleTried = 0;
  } else if (Stale != Port->StaleTried) {
    Port->StaleTried = Stale;
    Write16 (Port, Hw, TCPC_ALERT, Stale);
  }

  Alert       &= ALERT_PD & (UINT16) ~Stale;
  Port->Worked = (Alert != 0);

  if ((Alert & ALERT_RX_HARD_RESET) != 0) {
    // The source is about to take VBUS to 0 V and back to 5 V. The port
    // controller turned its receiver off.
    Port->HardResets++;
    ResetProtocol (Port);
    Port->DataHost = FALSE;
    ContractLost (Port, Hw);
    Write16 (Port, Hw, TCPC_ALERT, Alert);
    WriteHeaderInfo (Port, Hw);
    Write8 (Port, Hw, TCPC_RX_DETECT, RX_DETECT_SOP | RX_DETECT_HARD_RESET);
    SetState (Port, PdWaitCaps, NowMs);
    return;
  }

  // The result of the last transmission, before any message that answers it.
  if (((Alert & (ALERT_TX_SUCCESS | ALERT_TX_DISCARDED | ALERT_TX_FAILED)) != 0) &&
      (Port->Pending == PD_PENDING_HARD_RESET))
  {
    // Hard Reset went out (the port controller reports it with both
    // result bits and turns its receiver off). Both ends start over.
    ResetProtocol (Port);
    WriteHeaderInfo (Port, Hw);
    Write8 (Port, Hw, TCPC_RX_DETECT, RX_DETECT_SOP | RX_DETECT_HARD_RESET);
  } else if ((Alert & (ALERT_TX_SUCCESS | ALERT_TX_DISCARDED | ALERT_TX_FAILED)) != 0) {
    Pending       = Port->Pending;
    Port->Pending = (Pending == PD_PENDING_DR_SWAP) ? Pending : PD_PENDING_NONE;
    if ((Alert & ALERT_TX_SUCCESS) != 0) {
      Port->TxId = (Port->TxId + 1) & 7;
      if (Pending == PD_PENDING_DR_ACCEPT) {
        Port->DataHost = !Port->DataHost;
        WriteHeaderInfo (Port, Hw);
      }
    } else {
      Port->TxFailures++;
      if (Pending == PD_PENDING_DR_SWAP) {
        Port->Pending = PD_PENDING_NONE;
      }

      // A Request that did not go out: the source sends its capabilities
      // again, or resets.
      if ((Pending == PD_PENDING_REQUEST) && (Port->State == PdWaitAccept)) {
        SetState (Port, (Port->ContractMv != 0) ? PdReady : PdWaitCaps, NowMs);
      }
    }
  }

  if ((Alert & ALERT_RX_STATUS) != 0) {
    // Head: the byte count (frame type, header and objects) and the frame
    // type. Then the header and the objects from their own registers.
    Objects = 0;
    Header  = 0;
    if (Hw->Read (Hw->Context, TCPC_RX_BYTE_CNT, Head, sizeof (Head)) &&
        Hw->Read (Hw->Context, TCPC_RX_HDR, Raw, sizeof (Raw)))
    {
      Header  = (UINT16)(Raw[0] | ((UINT16)Raw[1] << 8));
      Objects = (Header >> 12) & 7;
      // Free the receive buffer before answering; a frame whose count and
      // header disagree is dropped.
      if ((Head[1] != 0) || ((UINTN)Head[0] != 3 + Objects * 4)) {
        Write16 (Port, Hw, TCPC_ALERT, Alert);
      } else if ((Objects != 0) && !Hw->Read (Hw->Context, TCPC_RX_DATA, Data, Objects * 4)) {
        Write16 (Port, Hw, TCPC_ALERT, Alert & ~RxUnread (Port));
      } else {
        Port->RxReadFails = 0;
        Write16 (Port, Hw, TCPC_ALERT, Alert);
        Received (Port, Hw, Header, Data, NowMs);
      }

      Alert = 0;
    } else {
      Alert &= ~RxUnread (Port);
    }
  }

  if (Alert != 0) {
    Write16 (Port, Hw, TCPC_ALERT, Alert);
  }

  // Timeouts. The source hard-resets on its own when it misses an answer,
  // so these only put the engine back in step.
  if ((Port->State == PdWaitAccept) && (NowMs - Port->StateSinceMs > PD_ACCEPT_TIMEOUT_MS)) {
    SetState (Port, (Port->ContractMv != 0) ? PdReady : PdWaitCaps, NowMs);
  } else if ((Port->State == PdWaitPsRdy) && (NowMs - Port->StateSinceMs > PD_PS_RDY_TIMEOUT_MS)) {
    ContractLost (Port, Hw);
    SetState (Port, PdWaitCaps, NowMs);
  } else if ((Port->State == PdReady) && !Port->DataHost && !Port->DrSwapAsked &&
             (Port->Pending == PD_PENDING_NONE) && (Port->SourcePdos != 0) &&
             ((Port->SourcePdo[0] & PDO_DUAL_ROLE_DATA) != 0) &&
             (NowMs - Port->StateSinceMs > PD_DR_SWAP_DELAY_MS))
  {
    // A dock: it powers this end and expects it to be the USB host.
    Port->DrSwapAsked = TRUE;
    Send (Port, Hw, CTRL_DR_SWAP, NULL, 0, PD_PENDING_DR_SWAP);
  }

  // A dock that acknowledges the DR_Swap but never answers it: without a
  // limit PdQuiet stayed FALSE, and the port was polled every 3 ms until the
  // cable was pulled.
  if (Port->Pending != PD_PENDING_DR_SWAP) {
    Port->SwapSinceMs = 0;
  } else if (Port->SwapSinceMs == 0) {
    Port->SwapSinceMs = NowMs;
  } else if (NowMs - Port->SwapSinceMs > PD_SWAP_TIMEOUT_MS) {
    Port->Pending       = PD_PENDING_NONE;
    Port->SwapSinceMs   = 0;
    Port->DrSwapRefused = TRUE;
  }
}
