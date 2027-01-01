// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// DisplayPort Alt Mode as a 5 V source and USB host over a TCPCI port
// controller. See UsbPdDpSrc.h.
//
// The transport follows mainline drivers/usb/typec/tcpm/tcpci.c
// (tcpci_set_roles, tcpci_set_pd_rx, tcpci_pd_transmit, tcpci_irq), as the
// Vita Pro's own kernel runs this HUSB311. The negotiation is
// Rk3576Fusb302Pd.c's.
//
// THIS FILE HAS NOT BEEN RUN ON HARDWARE.

#include "UsbPdDpSrc.h"
#include "../../../../../Silicon/Rockchip/RK3576/Library/Rk3576Fusb302Lib/UsbPdDp.h"

#define TCPC_ALERT            0x10
#define TCPC_ALERT_MASK       0x12
#define TCPC_POWER_CTRL       0x1C
#define TCPC_MSG_HDR_INFO     0x2E
#define TCPC_RX_DETECT        0x2F
#define TCPC_RX_BYTE_CNT      0x30    // then the frame type at 0x31
#define TCPC_RX_HDR           0x32
#define TCPC_RX_DATA          0x34
#define TCPC_TRANSMIT         0x50
#define TCPC_TX_BYTE_CNT      0x51
#define TCPC_TX_HDR           0x52
#define TCPC_TX_DATA          0x54

#define ALERT_RX_STATUS       0x0004U
#define ALERT_RX_HARD_RESET   0x0008U
#define ALERT_TX_FAILED       0x0010U
#define ALERT_TX_DISCARDED    0x0020U
#define ALERT_TX_SUCCESS      0x0040U
#define ALERT_RX_OVERFLOW     0x0400U
#define ALERT_TX              (ALERT_TX_FAILED | ALERT_TX_DISCARDED | ALERT_TX_SUCCESS)
#define ALERT_RX              (ALERT_RX_STATUS | ALERT_RX_OVERFLOW)
#define ALERT_PD              (ALERT_TX | ALERT_RX | ALERT_RX_HARD_RESET)

#define POWER_CTRL_VCONN      0x01U
#define HDR_INFO_SOURCE       0x01U
#define HDR_INFO_REV20        0x02U
#define HDR_INFO_DATA_HOST    0x08U
#define RX_DETECT_SOP         0x01U
#define RX_DETECT_HARD_RESET  0x20U
#define TRANSMIT_SOP_3_RETRY  0x30U
#define FRAME_SOP             0U
#define PD_RX_READ_TRIES      3

// Timers, in microseconds. The waits for an answer are longer than the
// specification's sender-response timers: a late answer costs nothing.
#define T_SEND_SOURCE_CAP  150000U
#define T_SENDER_RESPONSE  60000U
#define T_SRC_TRANSITION   30000U
#define T_VDM_RESPONSE     60000U
#define T_TX_DONE          10000U
#define T_HPD_WAIT         2000000U
#define T_VBUS_OFF         100000U    // VbusSet returns with VBUS run down
#define T_VBUS_ON          100000U
#define T_VCONN_ON         10000U
#define T_COLLISION        20000U

#define CAPS_TRIES         10
// A partner without Power Delivery (a keyboard, a disk) acknowledges
// nothing, nor does an adapter that gave up on it during the boot menu:
// three offers tell, and VBUS goes off once for the adapter. After that a
// Power Delivery sink listens within 0.62 s of VBUS (tTypeCSinkWaitCap).
#define CAPS_TRIES_SILENT  3
#define CAPS_TRIES_AGAIN   6
#define VDM_TRIES          4
#define SERVICE_MESSAGES   4

typedef struct {
  UINT16    Hdr;
  UINT32    Obj[7];
  UINT32    N;
} PD_MSG;

typedef enum {
  PdRxNone = 0,       // nothing there, or nothing within the time given
  PdRxDropped,        // one read and left out: not SOP, or a retransmission
  PdRxMsg,            // a message for the caller
  PdRxHardReset,      // the partner sent Hard Reset
  PdRxSoftReset,      // the partner sent Soft_Reset (answered)
  PdRxError           // a bus transfer failed
} PD_RX;

typedef struct {
  PD_DP_PORT        *Port;
  CONST PD_DP_HW    *Hw;
  CONST UINT32      *SinkCap;     // sink role: the answer to Get_Sink_Cap
  UINT32            SinkCaps;
} PD_CTX;

#define PD_HDR_POWER_SOURCE  0x0100U

STATIC
BOOLEAN
Write8 (
  IN PD_CTX  *Ctx,
  IN UINT8   Register,
  IN UINT8   Value
  )
{
  if (Ctx->Hw->Write (Ctx->Hw->Context, Register, &Value, 1)) {
    return TRUE;
  }

  Ctx->Port->BusErrors++;
  return FALSE;
}

STATIC
BOOLEAN
Write16 (
  IN PD_CTX  *Ctx,
  IN UINT8   Register,
  IN UINT16  Value
  )
{
  UINT8  Raw[2];

  Raw[0] = (UINT8)Value;
  Raw[1] = (UINT8)(Value >> 8);
  if (Ctx->Hw->Write (Ctx->Hw->Context, Register, Raw, 2)) {
    return TRUE;
  }

  Ctx->Port->BusErrors++;
  return FALSE;
}

STATIC
BOOLEAN
ReadAlert (
  IN  PD_CTX  *Ctx,
  OUT UINT16  *Alert
  )
{
  UINT8  Raw[2];

  if (!Ctx->Hw->Read (Ctx->Hw->Context, TCPC_ALERT, Raw, 2)) {
    Ctx->Port->BusErrors++;
    return FALSE;
  }

  *Alert               = (UINT16)(Raw[0] | ((UINT16)Raw[1] << 8));
  Ctx->Port->LastAlert = *Alert;
  return TRUE;
}

//
// The receiver on, as tcpci_set_roles and tcpci_set_pd_rx leave it for a
// source and host: our GoodCRCs say source, DFP, PD 2.0; SOP messages and
// Hard Reset are received; the PD alerts reach the ALERT line.
//
STATIC
BOOLEAN
PdInit (
  IN PD_CTX  *Ctx
  )
{
  UINT8  Power;

  Ctx->Port->TxId     = 0;
  Ctx->Port->RxId     = -1;
  Ctx->Port->Contract = FALSE;
  Ctx->Port->Live     = FALSE;
  if (!Ctx->Hw->Read (Ctx->Hw->Context, TCPC_POWER_CTRL, &Power, 1)) {
    Ctx->Port->BusErrors++;
    return FALSE;
  }

  Power = (UINT8)((Power & ~POWER_CTRL_VCONN) | (Ctx->Port->Vconn ? POWER_CTRL_VCONN : 0));
  if (!Write8 (Ctx, TCPC_RX_DETECT, 0) ||
      !Write8 (Ctx, TCPC_POWER_CTRL, Power) ||
      !Write8 (Ctx, TCPC_MSG_HDR_INFO, HDR_INFO_SOURCE | HDR_INFO_REV20 | HDR_INFO_DATA_HOST) ||
      !Write16 (Ctx, TCPC_ALERT, ALERT_PD) ||
      !Write16 (Ctx, TCPC_ALERT_MASK, ALERT_PD) ||
      !Write8 (Ctx, TCPC_RX_DETECT, RX_DETECT_SOP | RX_DETECT_HARD_RESET))
  {
    return FALSE;
  }

  Ctx->Port->Live = TRUE;
  return TRUE;
}

//
// One SOP message out, waiting for the partner's GoodCRC (TX_SUCCESS) or
// the controller giving up (TX_FAILED after its retries, TX_DISCARDED when
// a message came in first). The MessageID moves on only after a GoodCRC.
//
STATIC
BOOLEAN
PdTx (
  IN PD_CTX        *Ctx,
  IN UINT32        Type,
  IN CONST UINT32  *Obj,
  IN UINT32        N
  )
{
  UINT8   Data[7 * 4];
  UINT32  Index;
  UINT64  End;
  UINT16  Alert;
  UINT16  Header;

  if (N > 7) {
    return FALSE;
  }

  for (Index = 0; Index < N; Index++) {
    Data[4 * Index]     = (UINT8)Obj[Index];
    Data[4 * Index + 1] = (UINT8)(Obj[Index] >> 8);
    Data[4 * Index + 2] = (UINT8)(Obj[Index] >> 16);
    Data[4 * Index + 3] = (UINT8)(Obj[Index] >> 24);
  }

  // UpdHeader is a source's and a host's; as the sink the power role bit
  // is 0, the data role still host.
  Header = UpdHeader (Type, N, Ctx->Port->TxId);
  if (Ctx->Port->SinkRole) {
    Header &= (UINT16)~PD_HDR_POWER_SOURCE;
  }

  if (!Write16 (Ctx, TCPC_ALERT, ALERT_TX) ||
      !Write8 (Ctx, TCPC_TX_BYTE_CNT, (UINT8)(2 + 4 * N)) ||
      !Write16 (Ctx, TCPC_TX_HDR, Header))
  {
    return FALSE;
  }

  if ((N != 0) && !Ctx->Hw->Write (Ctx->Hw->Context, TCPC_TX_DATA, Data, 4 * N)) {
    Ctx->Port->BusErrors++;
    return FALSE;
  }

  if (!Write8 (Ctx, TCPC_TRANSMIT, TRANSMIT_SOP_3_RETRY)) {
    return FALSE;
  }

  End = Ctx->Hw->NowUs (Ctx->Hw->Context) + T_TX_DONE;
  do {
    if (!ReadAlert (Ctx, &Alert)) {
      return FALSE;
    }

    if ((Alert & ALERT_TX) != 0) {
      Write16 (Ctx, TCPC_ALERT, Alert & ALERT_TX);
      if ((Alert & ALERT_TX_SUCCESS) != 0) {
        Ctx->Port->TxId = (Ctx->Port->TxId + 1) & 7;
        return TRUE;
      }

      break;
    }

    Ctx->Hw->DelayUs (Ctx->Hw->Context, 200);
  } while (Ctx->Hw->NowUs (Ctx->Hw->Context) < End);

  Ctx->Port->TxFailures++;
  return FALSE;
}

STATIC
BOOLEAN
PdTxCtrl (
  IN PD_CTX  *Ctx,
  IN UINT32  Type
  )
{
  return PdTx (Ctx, Type, NULL, 0);
}

STATIC
BOOLEAN
PdTxSourceCaps (
  IN PD_CTX  *Ctx
  )
{
  Ctx->Port->CapsSent++;
  return PdTx (Ctx, PD_DATA_SOURCE_CAP, &Ctx->Port->Pdo, 1);
}

//
// The message the controller holds, or none (tcpci_irq's RX_STATUS part).
// Clearing RX_STATUS is what lets the controller take the next one. A
// repeat of the last MessageID is a retransmission whose GoodCRC was lost
// and is dropped; so is anything that is not SOP.
//
STATIC
PD_RX
PdRxOne (
  IN  PD_CTX  *Ctx,
  OUT PD_MSG  *Msg
  )
{
  UINT16   Alert;
  UINT8    Head[2];
  UINT8    Raw[2];
  UINT8    Data[7 * 4];
  UINT32   Index;
  UINT32   Id;
  BOOLEAN  Ok;

  if (!ReadAlert (Ctx, &Alert)) {
    return PdRxError;
  }

  if ((Alert & ALERT_RX_HARD_RESET) != 0) {
    Write16 (Ctx, TCPC_ALERT, ALERT_RX_HARD_RESET | (Alert & ALERT_RX));
    Ctx->Port->HardResets++;
    Ctx->Port->Contract = FALSE;
    return PdRxHardReset;
  }

  if ((Alert & ALERT_RX_STATUS) == 0) {
    // Nothing to read. An overflow flag, or the result of a transmission
    // nobody waited for any more, would hold the ALERT line low: clear it.
    if ((Alert & (ALERT_RX_OVERFLOW | ALERT_TX)) != 0) {
      Write16 (Ctx, TCPC_ALERT, Alert & (ALERT_RX_OVERFLOW | ALERT_TX));
    }

    return PdRxNone;
  }

  // The partner has its GoodCRC and does not repeat the message: a read that
  // fails is made again before the buffer is released.
  for (Index = 0, Ok = FALSE; !Ok && (Index < PD_RX_READ_TRIES); Index++) {
    Msg->N   = 0;
    Msg->Hdr = 0;
    Ok       = Ctx->Hw->Read (Ctx->Hw->Context, TCPC_RX_BYTE_CNT, Head, 2) &&
               Ctx->Hw->Read (Ctx->Hw->Context, TCPC_RX_HDR, Raw, 2);
    if (Ok) {
      Msg->Hdr = (UINT16)(Raw[0] | ((UINT16)Raw[1] << 8));
      Msg->N   = UpdHdrObjects (Msg->Hdr);
      // The count covers the frame type, the header and the objects.
      if ((UINT32)Head[0] < 3 + 4 * Msg->N) {
        Msg->N = 0;
        Ok     = FALSE;
        break;
      } else if (Msg->N != 0) {
        Ok = Ctx->Hw->Read (Ctx->Hw->Context, TCPC_RX_DATA, Data, 4 * Msg->N);
      }
    }
  }

  // Read or not, the controller's buffer is released.
  Write16 (Ctx, TCPC_ALERT, Alert & ALERT_RX);
  if (!Ok) {
    Ctx->Port->BusErrors++;
    return PdRxError;
  }

  for (Index = 0; Index < Msg->N; Index++) {
    Msg->Obj[Index] = Data[4 * Index] | ((UINT32)Data[4 * Index + 1] << 8) |
                      ((UINT32)Data[4 * Index + 2] << 16) | ((UINT32)Data[4 * Index + 3] << 24);
  }

  if ((Head[1] != FRAME_SOP) || UpdIsCtrl (Msg->Hdr, PD_CTRL_GOODCRC)) {
    return PdRxDropped;
  }

  Id = UpdHdrMsgId (Msg->Hdr);
  if (!UpdIsCtrl (Msg->Hdr, PD_CTRL_SOFT_RESET) && (Ctx->Port->RxId == (INT8)Id)) {
    return PdRxDropped;
  }

  Ctx->Port->RxId = (INT8)Id;
  Ctx->Port->Received++;
  return PdRxMsg;
}

// The partner's DP Status, from a Status Update ACK or an Attention.
STATIC
VOID
TakeStatus (
  IN PD_CTX  *Ctx,
  IN UINT32  Status
  )
{
  Ctx->Port->StatusVdo = Status;
  Ctx->Port->Hpd       = (Status & UPD_DP_STATUS_HPD) != 0;
}

//
// A message the caller was not waiting for, answered as tcpm.c answers it
// in SRC_READY: Soft_Reset with Accept and our capabilities again, a
// Request with Accept or Reject and PS_RDY, Get_Source_Cap with our
// capabilities, the role swaps and Get_Sink_Cap with Reject, a partner's
// VDM request with NAK, and an Attention by taking its DP Status.
//
STATIC
PD_RX
PdUnsolicited (
  IN PD_CTX        *Ctx,
  IN CONST PD_MSG  *Msg
  )
{
  UINT32  Nak;

  if (UpdIsCtrl (Msg->Hdr, PD_CTRL_SOFT_RESET)) {
    // The protocol layer starts over; the partner stays in its modes.
    // Both MessageID counters go back to none before the Accept (tcpm.c
    // SOFT_RESET), so the Accept is number 0 and what follows is 1.
    Ctx->Port->TxId = 0;
    Ctx->Port->RxId = -1;
    PdTxCtrl (Ctx, PD_CTRL_ACCEPT);
    Ctx->Port->Contract = FALSE;
    Ctx->Port->SoftResets++;
    return PdRxSoftReset;
  }

  if (Ctx->Port->SinkRole) {
    // As the power sink, in the short time the mode is being entered. A
    // new offer from the source means a new Request, which is the sink
    // engine's to make: give up here and let it start again.
    if (UpdIsData (Msg->Hdr, PD_DATA_SOURCE_CAP)) {
      Ctx->Port->Contract = FALSE;
      return PdRxSoftReset;
    }

    if (UpdIsCtrl (Msg->Hdr, PD_CTRL_GET_SINK_CAP) && (Ctx->SinkCaps != 0)) {
      PdTx (Ctx, PD_DATA_SINK_CAP, Ctx->SinkCap, Ctx->SinkCaps);
      return PdRxNone;
    }

    if (UpdIsCtrl (Msg->Hdr, PD_CTRL_GET_SOURCE_CAP) || UpdIsCtrl (Msg->Hdr, PD_CTRL_GET_SINK_CAP) ||
        UpdIsCtrl (Msg->Hdr, PD_CTRL_DR_SWAP) || UpdIsCtrl (Msg->Hdr, PD_CTRL_PR_SWAP) ||
        UpdIsCtrl (Msg->Hdr, PD_CTRL_VCONN_SWAP))
    {
      PdTxCtrl (Ctx, PD_CTRL_REJECT);
      return PdRxNone;
    }
  } else {
    if (UpdIsData (Msg->Hdr, PD_DATA_REQUEST)) {
      if (UpdRequestOk (Msg->Obj[0], Ctx->Port->Pdo) && PdTxCtrl (Ctx, PD_CTRL_ACCEPT)) {
        Ctx->Hw->DelayUs (Ctx->Hw->Context, T_SRC_TRANSITION);
        Ctx->Port->Contract = PdTxCtrl (Ctx, PD_CTRL_PS_RDY);
      } else {
        PdTxCtrl (Ctx, PD_CTRL_REJECT);
      }

      return PdRxNone;
    }

    if (UpdIsCtrl (Msg->Hdr, PD_CTRL_GET_SOURCE_CAP)) {
      PdTxSourceCaps (Ctx);
      return PdRxNone;
    }

    if (UpdIsCtrl (Msg->Hdr, PD_CTRL_GET_SINK_CAP) || UpdIsCtrl (Msg->Hdr, PD_CTRL_DR_SWAP) ||
        UpdIsCtrl (Msg->Hdr, PD_CTRL_PR_SWAP) || UpdIsCtrl (Msg->Hdr, PD_CTRL_VCONN_SWAP))
    {
      PdTxCtrl (Ctx, PD_CTRL_REJECT);
      return PdRxNone;
    }
  }

  if (UpdIsData (Msg->Hdr, PD_DATA_VENDOR_DEF) && UpdVdmStructured (Msg->Obj[0])) {
    if ((UpdVdmCmd (Msg->Obj[0]) == UPD_VDM_ATTENTION) && (UpdVdmSvid (Msg->Obj[0]) == UPD_SVID_DP)) {
      Ctx->Port->Attentions++;
      if (Msg->N >= 2) {
        TakeStatus (Ctx, Msg->Obj[1]);
      }
    } else if (UpdVdmCmdType (Msg->Obj[0]) == UPD_VDM_REQ) {
      Nak = UpdVdmHeader (
              UpdVdmSvid (Msg->Obj[0]),
              UpdVdmCmd (Msg->Obj[0]),
              UpdVdmObjPos (Msg->Obj[0]),
              UPD_VDM_NAK
              );
      PdTx (Ctx, PD_DATA_VENDOR_DEF, &Nak, 1);
    }
  }

  return PdRxNone;
}

// Wait up to Us for a message the caller wants, answering everything else
// on the way.
typedef BOOLEAN (*PD_WANT)(
  IN CONST PD_MSG  *Msg,
  IN UINT32        Arg
  );

STATIC
PD_RX
PdWait (
  IN  PD_CTX   *Ctx,
  IN  PD_WANT  Want,
  IN  UINT32   Arg,
  IN  UINT32   Us,
  OUT PD_MSG   *Msg
  )
{
  UINT64  End;
  PD_RX   Rx;

  End = Ctx->Hw->NowUs (Ctx->Hw->Context) + Us;
  do {
    Rx = PdRxOne (Ctx, Msg);
    if (Rx == PdRxMsg) {
      if ((Want != NULL) && Want (Msg, Arg)) {
        return PdRxMsg;
      }

      Rx = PdUnsolicited (Ctx, Msg);
      if (Rx == PdRxSoftReset) {
        return Rx;
      }

      continue;
    }

    if ((Rx == PdRxHardReset) || (Rx == PdRxError)) {
      return Rx;
    }

    if (Rx == PdRxDropped) {
      continue;
    }

    Ctx->Hw->DelayUs (Ctx->Hw->Context, 200);
  } while (Ctx->Hw->NowUs (Ctx->Hw->Context) < End);

  return PdRxNone;
}

STATIC
BOOLEAN
WantRequest (
  IN CONST PD_MSG  *Msg,
  IN UINT32        Arg
  )
{
  (VOID)Arg;
  return UpdIsData (Msg->Hdr, PD_DATA_REQUEST);
}

STATIC
BOOLEAN
WantVdmAnswer (
  IN CONST PD_MSG  *Msg,
  IN UINT32        SvidCmd
  )
{
  return UpdIsData (Msg->Hdr, PD_DATA_VENDOR_DEF) &&
         UpdVdmIsAnswer (Msg->Obj[0], SvidCmd >> 16, SvidCmd & 0xFF);
}

STATIC
BOOLEAN
WantDpHpd (
  IN CONST PD_MSG  *Msg,
  IN UINT32        Arg
  )
{
  (VOID)Arg;
  return UpdIsData (Msg->Hdr, PD_DATA_VENDOR_DEF) && (Msg->N >= 2) &&
         (UpdVdmCmd (Msg->Obj[0]) == UPD_VDM_ATTENTION) &&
         (UpdVdmSvid (Msg->Obj[0]) == UPD_SVID_DP) &&
         ((Msg->Obj[1] & UPD_DP_STATUS_HPD) != 0);
}

//
// Source_Capabilities until a Request comes, then Accept, tSrcTransition
// (VBUS does not change: 5 V is what it already is) and PS_RDY. A Request
// for more than is offered gets Reject and the capabilities again.
//
STATIC
PD_RX
PdContract (
  IN PD_CTX  *Ctx
  )
{
  PD_MSG   Msg;
  PD_RX    Rx;
  UINT32   Try;
  UINT32   Tries;
  UINT32   Silent;
  BOOLEAN  Heard;

  Tries  = (Ctx->Hw->CapsTries != 0) ? Ctx->Hw->CapsTries : CAPS_TRIES;
  Silent = Tries;
  if ((Ctx->Hw->CapsTries == 0) && (Ctx->Hw->VbusSet != NULL)) {
    Silent = Ctx->Port->VbusCycled ? CAPS_TRIES_AGAIN : CAPS_TRIES_SILENT;
  }

  Heard = FALSE;
  for (Try = 0; Try < (Heard ? Tries : Silent) && !Ctx->Port->Contract; Try++) {
    if (!PdTxSourceCaps (Ctx)) {
      // No GoodCRC (nothing listens yet), or the partner sent something
      // at the same moment: read and answer that while waiting.
      Rx = PdWait (Ctx, NULL, 0, T_SEND_SOURCE_CAP, &Msg);
      if ((Rx == PdRxHardReset) || (Rx == PdRxError)) {
        return Rx;
      }

      Heard = (BOOLEAN)(Heard || (Ctx->Port->RxId >= 0));
      continue;
    }

    Heard = TRUE;
    Rx = PdWait (Ctx, WantRequest, 0, T_SENDER_RESPONSE, &Msg);
    if ((Rx == PdRxHardReset) || (Rx == PdRxError)) {
      return Rx;
    }

    if (Rx != PdRxMsg) {
      continue;
    }

    if (UpdRequestOk (Msg.Obj[0], Ctx->Port->Pdo) && PdTxCtrl (Ctx, PD_CTRL_ACCEPT)) {
      Ctx->Hw->DelayUs (Ctx->Hw->Context, T_SRC_TRANSITION);
      Ctx->Port->Contract = PdTxCtrl (Ctx, PD_CTRL_PS_RDY);
    } else {
      PdTxCtrl (Ctx, PD_CTRL_REJECT);
    }
  }

  return Ctx->Port->Contract ? PdRxMsg : PdRxNone;
}

//
// One structured VDM request and its answer. BUSY is asked again (three
// times, as tcpm.c's VDM retries); a timeout too. TRUE only for an ACK.
//
STATIC
BOOLEAN
PdVdm (
  IN  PD_CTX        *Ctx,
  IN  UINT32        Svid,
  IN  UINT32        Cmd,
  IN  UINT32        ObjPos,
  IN  CONST UINT32  *Vdo,
  OUT PD_MSG        *Ans
  )
{
  UINT32  Obj[2];
  UINT32  N;
  UINT32  Try;
  PD_RX   Rx;

  Ans->N   = 0;
  Ans->Hdr = 0;
  Obj[0]   = UpdVdmHeader (Svid, Cmd, ObjPos, UPD_VDM_REQ);
  N        = 1;
  if (Vdo != NULL) {
    Obj[1] = *Vdo;
    N      = 2;
  }

  for (Try = 0; Try < VDM_TRIES; Try++) {
    if (!PdTx (Ctx, PD_DATA_VENDOR_DEF, Obj, N)) {
      // Discarded because the partner sent something at the same moment
      // (a dock asking for capabilities or a swap right after the
      // contract), or no GoodCRC. Read and answer what is there first: the
      // port controller sends nothing while it holds a received message.
      Rx = PdWait (Ctx, NULL, 0, T_COLLISION, Ans);
      Ans->N   = 0;
      Ans->Hdr = 0;
      if (Rx != PdRxNone) {
        return FALSE;
      }

      continue;
    }

    Rx = PdWait (Ctx, WantVdmAnswer, (Svid << 16) | Cmd, T_VDM_RESPONSE, Ans);
    if (Rx != PdRxMsg) {
      if (Rx == PdRxNone) {
        continue;
      }

      return FALSE;
    }

    switch (UpdVdmCmdType (Ans->Obj[0])) {
      case UPD_VDM_ACK:
        return TRUE;
      case UPD_VDM_BUSY:
        Ctx->Hw->DelayUs (Ctx->Hw->Context, 50000);
        continue;
      default:
        return FALSE;
    }
  }

  return FALSE;
}

//
// Discovery and entry, in tcpm.c's order: Discover Identity, SVIDs, Modes
// for 0xFF01; then Enter Mode, DP Status Update and DP Configure
// (displayport.c).
//
STATIC
VOID
PdEnterDp (
  IN PD_CTX  *Ctx
  )
{
  PD_DP_PORT  *Dp;
  PD_MSG      Ans;
  UINT32      Index;
  UINT32      ObjPos;
  UINT32      Vdo;
  UINT32      Pin;
  PD_RX       Rx;

  Dp = Ctx->Port;
  if (!PdVdm (Ctx, UPD_SVID_PD, UPD_VDM_DISC_IDENT, 0, NULL, &Ans) || (Ans.N < 2) ||
      !UpdIdModal (Ans.Obj[1]))
  {
    if (Ans.N >= 2) {
      Dp->IdHeader = Ans.Obj[1];
    }

    return;
  }

  Dp->IdHeader = Ans.Obj[1];
  Dp->Step     = PdDpStepIdentity;

  if (!PdVdm (Ctx, UPD_SVID_PD, UPD_VDM_DISC_SVID, 0, NULL, &Ans) || (Ans.N < 2) ||
      !UpdSvidsHave (&Ans.Obj[1], Ans.N - 1, UPD_SVID_DP))
  {
    return;
  }

  Dp->Step = PdDpStepSvid;

  if (!PdVdm (Ctx, UPD_SVID_DP, UPD_VDM_DISC_MODES, 0, NULL, &Ans)) {
    return;
  }

  ObjPos = 0;
  for (Index = 1; Index < Ans.N; Index++) {
    if (UpdDpModeUsable (Ans.Obj[Index])) {
      ObjPos      = Index;
      Dp->ModeVdo = Ans.Obj[Index];
      break;
    }
  }

  if (ObjPos == 0) {
    return;
  }

  Dp->Step = PdDpStepModes;

  if (!PdVdm (Ctx, UPD_SVID_DP, UPD_VDM_ENTER_MODE, ObjPos, NULL, &Ans)) {
    return;
  }

  Dp->Step = PdDpStepEntered;

  Vdo = UPD_DP_OUR_STATUS;
  if (!PdVdm (Ctx, UPD_SVID_DP, UPD_VDM_DP_STATUS, ObjPos, &Vdo, &Ans)) {
    return;
  }

  if (Ans.N >= 2) {
    TakeStatus (Ctx, Ans.Obj[1]);
  }

  Dp->Step = PdDpStepStatus;

  Pin = UpdDpPickPin (Dp->ModeVdo);
  if (Pin == 0) {
    return;
  }

  Dp->ConfigVdo = UpdDpConfigVdo (Dp->ModeVdo, Pin);
  if (!PdVdm (Ctx, UPD_SVID_DP, UPD_VDM_DP_CONFIG, ObjPos, &Dp->ConfigVdo, &Ans)) {
    return;
  }

  Dp->Step       = PdDpStepConfigured;
  Dp->Configured = TRUE;
  Dp->PinName    = UpdDpPinName (Pin);

  // An adapter raises HPD once its own DP or HDMI side has a monitor; the
  // Status ACK may have come first. Wait a little for the Attention.
  if (!Dp->Hpd) {
    Rx = PdWait (Ctx, WantDpHpd, 0, (Ctx->Hw->HpdWaitUs != 0) ? Ctx->Hw->HpdWaitUs : T_HPD_WAIT, &Ans);
    if (Rx == PdRxMsg) {
      Dp->Attentions++;
      TakeStatus (Ctx, Ans.Obj[1]);
    } else if (Rx == PdRxHardReset) {
      Dp->Configured = FALSE;   // the partner left the mode
      Dp->Step       = PdDpStepContract;
    }
  }
}

CONST CHAR8 *
PdDpStepName (
  IN PD_DP_STEP  Step
  )
{
  STATIC CONST CHAR8  *CONST  Names[] = {
    "none", "PD on, no contract", "contract", "identity (modal)", "SVID 0xFF01",
    "DP mode", "mode entered", "DP status", "configured"
  };

  return ((UINTN)Step < sizeof (Names) / sizeof (Names[0])) ? Names[Step] : "?";
}

VOID
PdDpEnter (
  IN OUT PD_DP_PORT      *Port,
  IN     CONST PD_DP_HW  *Hw,
  IN     BOOLEAN         Vconn,
  IN     UINT32          Milliamps
  )
{
  PD_CTX      Ctx;
  PD_DP_PORT  Clear = { 0 };
  UINT32      Attempt;
  UINT32      Resets;
  PD_RX       Rx;

  *Port         = Clear;
  Port->PinName = '-';
  Port->RxId    = -1;
  Port->Vconn   = Vconn;
  Port->Pdo     = UpdSourcePdo ((Milliamps != 0) ? Milliamps : 500);
  Ctx.Port      = Port;
  Ctx.Hw        = Hw;
  Ctx.SinkCap   = NULL;
  Ctx.SinkCaps  = 0;

  for (Attempt = 0; Attempt < 3 && Port->Step < PdDpStepConfigured; Attempt++) {
    if (!PdInit (&Ctx)) {
      break;
    }

    if (Port->Vconn && (Attempt == 0)) {
      Hw->DelayUs (Hw->Context, T_VCONN_ON);   // the adapter's controller powers up
    }

    Port->Step = PdDpStepPdInit;
    Resets     = Port->HardResets;
    Rx         = PdContract (&Ctx);
    if (Port->Contract) {
      Port->Step = PdDpStepContract;
      PdEnterDp (&Ctx);
      if (Port->HardResets != Resets) {
        Rx = PdRxHardReset;
      }
    }

    if ((Rx == PdRxHardReset) || ((Rx == PdRxNone) && !Port->Contract)) {
      // A hard reset from the partner, or no Request at all: a sink that
      // gave up on Power Delivery (its wait for capabilities ran out while
      // VBUS was on through the boot menu) starts over only after VBUS
      // goes away. A source answers a hard reset the same way.
      if ((Hw->VbusSet == NULL) || Port->VbusCycled) {
        break;
      }

      Hw->VbusSet (Hw->Context, FALSE);
      Hw->DelayUs (Hw->Context, T_VBUS_OFF);
      Hw->VbusSet (Hw->Context, TRUE);
      Hw->DelayUs (Hw->Context, T_VBUS_ON);
      Port->VbusCycled = TRUE;
      continue;
    }

    if (Rx == PdRxError) {
      break;
    }

    if (!Port->Contract) {
      // A Soft_Reset during discovery: once more from the capabilities.
      continue;
    }

    break;
  }

  // A partner that never made a contract (a keyboard, a disk) has nothing
  // more to say over Power Delivery: receiver off, so that the OS is not
  // asked to poll fast for it.
  if (Port->Live && !Port->Contract) {
    PdDpStop (Port, Hw);
  }
}

VOID
PdDpEnterAsSink (
  IN OUT PD_DP_PORT      *Port,
  IN     CONST PD_DP_HW  *Hw,
  IN OUT UINT8           *TxId,
  IN OUT UINT8           *RxId,
  IN     CONST UINT32    *SinkCap,
  IN     UINT32          SinkCaps
  )
{
  PD_CTX      Ctx;
  PD_DP_PORT  Clear = { 0 };

  *Port          = Clear;
  Port->PinName  = '-';
  Port->SinkRole = TRUE;
  Port->Contract = TRUE;
  Port->Step     = PdDpStepContract;
  Port->TxId     = *TxId & 7;
  Port->RxId     = (*RxId == 0xFF) ? -1 : (INT8)(*RxId & 7);
  Ctx.Port       = Port;
  Ctx.Hw         = Hw;
  Ctx.SinkCap    = SinkCap;
  Ctx.SinkCaps   = SinkCaps;

  PdEnterDp (&Ctx);

  *TxId = Port->TxId;
  *RxId = (Port->RxId < 0) ? 0xFF : (UINT8)Port->RxId;
}

VOID
PdDpService (
  IN OUT PD_DP_PORT      *Port,
  IN     CONST PD_DP_HW  *Hw
  )
{
  PD_CTX  Ctx;
  PD_MSG  Msg;
  PD_RX   Rx;
  UINT32  Count;

  if (!Port->Live) {
    return;
  }

  Ctx.Port     = Port;
  Ctx.Hw       = Hw;
  Ctx.SinkCap  = NULL;
  Ctx.SinkCaps = 0;
  for (Count = 0; Count < SERVICE_MESSAGES; Count++) {
    Rx = PdRxOne (&Ctx, &Msg);
    if (Rx == PdRxMsg) {
      if (PdUnsolicited (&Ctx, &Msg) == PdRxSoftReset) {
        // The partner wants a new contract: offer again. Its Request is
        // answered by a later call.
        PdTxSourceCaps (&Ctx);
      }

      continue;
    }

    if (Rx == PdRxDropped) {
      continue;
    }

    if (Rx == PdRxHardReset) {
      // The partner left its modes. Starting again takes seconds and a
      // VBUS cycle, which only PdDpEnter does: the picture is gone until
      // the next boot. Keep acknowledging so that USB keeps working.
      Port->Contract   = FALSE;
      Port->Configured = FALSE;
      Port->Hpd        = FALSE;
      Port->TxId       = 0;
      Port->RxId       = -1;
      Write8 (&Ctx, TCPC_RX_DETECT, RX_DETECT_SOP | RX_DETECT_HARD_RESET);
    }

    break;
  }
}

VOID
PdDpStop (
  IN OUT PD_DP_PORT      *Port,
  IN     CONST PD_DP_HW  *Hw
  )
{
  PD_CTX  Ctx;
  UINT8   Power;

  if (!Port->Live) {
    return;
  }

  Ctx.Port     = Port;
  Ctx.Hw       = Hw;
  Ctx.SinkCap  = NULL;
  Ctx.SinkCaps = 0;
  Write8 (&Ctx, TCPC_RX_DETECT, 0);
  Write16 (&Ctx, TCPC_ALERT_MASK, 0);
  Write16 (&Ctx, TCPC_ALERT, ALERT_PD);
  if (Port->Vconn && Hw->Read (Hw->Context, TCPC_POWER_CTRL, &Power, 1)) {
    Write8 (&Ctx, TCPC_POWER_CTRL, (UINT8)(Power & ~POWER_CTRL_VCONN));
  }

  Port->Live       = FALSE;
  Port->Contract   = FALSE;
  Port->Configured = FALSE;
  Port->Hpd        = FALSE;
  Port->Vconn      = FALSE;
}
