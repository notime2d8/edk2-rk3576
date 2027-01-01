// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host test for UsbPd.c: a TCPCI port controller and a PD source, modelled
// just far enough to drive the sink through its exchanges.
//   make && ./pd-test
#include <stdio.h>
#include <string.h>
#include "../../UsbPd.h"

#define FIXED(mv, ma) ((((uint32_t)(mv) / 50) << 10) | ((uint32_t)(ma) / 10))
#define DUAL_DATA (1u << 25)

static struct {
  uint8_t  reg[256];
  uint16_t alert;
  uint8_t  rx[32];          /* count, frame type, header, objects */
  int      rx_full;
  uint8_t  tx[32];
  int      tx_len;          /* a frame waits for the source to take it */
  int      transmits;
  int      fail_bus;
  int      fail_reg, fail_count;  /* so many reads of this register fail */
  uint32_t transition_mv, contract_mv, contract_ma;
  int      contract_calls, transition_calls;
} t;

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static BOOLEAN rd(void *c, UINT8 r, UINT8 *d, UINTN n)
{
  (void)c;
  if (t.fail_bus) return FALSE;
  if (t.fail_count && r == t.fail_reg) { t.fail_count--; return FALSE; }
  if (r == 0x10 && n == 2) { d[0] = (uint8_t)t.alert; d[1] = (uint8_t)(t.alert >> 8); return TRUE; }
  if (r == 0x30) { memcpy(d, t.rx, n); return TRUE; }
  if (r == 0x32) { memcpy(d, t.rx + 2, n); return TRUE; }
  if (r == 0x34) { memcpy(d, t.rx + 4, n); return TRUE; }
  memcpy(d, &t.reg[r], n);
  return TRUE;
}

static BOOLEAN wr(void *c, UINT8 r, const UINT8 *d, UINTN n)
{
  (void)c;
  if (t.fail_bus) return FALSE;
  if (r == 0x10 && n == 2) {              /* write 1 to clear */
    uint16_t v = (uint16_t)(d[0] | (d[1] << 8));
    t.alert &= (uint16_t)~v;
    if (v & 0x0004) t.rx_full = 0;
    return TRUE;
  }
  if (r == 0x51) { t.tx[0] = d[0]; return TRUE; }
  if (r == 0x52) { memcpy(t.tx + 1, d, n); return TRUE; }
  if (r == 0x54) { memcpy(t.tx + 3, d, n); return TRUE; }
  if (r == 0x50) { t.reg[0x50] = d[0]; if ((d[0] & 7) != 5) t.tx_len = t.tx[0] + 1; t.transmits++; return TRUE; }
  memcpy(&t.reg[r], d, n);
  return TRUE;
}

static void transition(void *c, UINT32 mv) { (void)c; t.transition_mv = mv; t.transition_calls++; }
static void contract(void *c, UINT32 mv, UINT32 ma) { (void)c; t.contract_mv = mv; t.contract_ma = ma; t.contract_calls++; }
static const PD_HW hw = { rd, wr, transition, contract, NULL };

/* The source's side. */
static int src_id;
static void source_sends(int type, const uint32_t *obj, int n, int data_host)
{
  uint16_t h = (uint16_t)(type | (1 << 6) | (1 << 8) | (data_host ? 1 << 5 : 0) | ((src_id & 7) << 9) | (n << 12));
  CHECK(!t.rx_full, "receive buffer still full when the source sends type %d", type);
  t.rx[0] = (uint8_t)(3 + n * 4);
  t.rx[1] = 0;
  t.rx[2] = (uint8_t)h;
  t.rx[3] = (uint8_t)(h >> 8);
  for (int i = 0; i < n; i++) memcpy(&t.rx[4 + i * 4], &obj[i], 4);
  t.rx_full = 1;
  t.alert |= 0x0004;
  src_id++;
}

/* Take the sink's frame off the wire and acknowledge it. Returns the type, -1 for none. */
static uint16_t last_header;
static uint32_t last_obj[7];
static int source_takes(void)
{
  if (!t.tx_len) return -1;
  last_header = (uint16_t)(t.tx[1] | (t.tx[2] << 8));
  memcpy(last_obj, &t.tx[3], sizeof(last_obj) < (size_t)t.tx_len ? sizeof(last_obj) : (size_t)t.tx_len);
  t.tx_len = 0;
  t.alert |= 0x0040;                     /* TX success: the source sent GoodCRC */
  return last_header & 0x1f;
}

static void reset(PD_PORT *p)
{
  memset(&t, 0, sizeof(t));
  memset(p, 0, sizeof(*p));
  src_id = 0;
}

/* Attach and negotiate against a source with these supplies. */
static void negotiate(PD_PORT *p, const uint32_t *caps, int n, uint64_t *now)
{
  CHECK(PdAttach(p, &hw, FALSE, *now), "attach failed");
  source_sends(1, caps, n, 1);
  PdService(p, &hw, *now += 2);
  CHECK(source_takes() == 2, "expected a Request");
  PdService(p, &hw, *now += 2);                    /* TX success */
  source_sends(3, NULL, 0, 1);                     /* Accept */
  PdService(p, &hw, *now += 2);
  source_sends(6, NULL, 0, 1);                     /* PS_RDY */
  PdService(p, &hw, *now += 30);
}

static void test_choose(void)
{
  uint32_t mv = 0, ma = 0;
  const uint32_t typical[] = { FIXED(5000, 3000), FIXED(9000, 3000), FIXED(12000, 2500), FIXED(15000, 2000), FIXED(20000, 3250) };
  const uint32_t weak[] = { FIXED(5000, 3000), FIXED(9000, 1670) };
  const uint32_t only5[] = { FIXED(5000, 1500) };
  const uint32_t pps[] = { FIXED(5000, 3000), 0xC0DC3230u /* augmented */, FIXED(9000, 2220) };
  printf("PdChoose\n");
  CHECK(PdChoose(typical, 5, &mv, &ma) == 2 && mv == 9000 && ma == 2000, "typical 65 W source: got %u mV %u mA", mv, ma);
  CHECK(PdChoose(weak, 2, &mv, &ma) == 1 && mv == 5000 && ma == 3000, "15 W source: got %u mV %u mA", mv, ma);
  CHECK(PdChoose(only5, 1, &mv, &ma) == 1 && mv == 5000 && ma == 1500, "5 V only: got %u mV %u mA", mv, ma);
  CHECK(PdChoose(pps, 3, &mv, &ma) == 3 && mv == 9000 && ma == 2000, "source with a PPS object: got %u mV %u mA", mv, ma);
  CHECK(PdChoose(NULL, 0, &mv, &ma) == 0, "no objects");
}

static void test_contract(void)
{
  PD_PORT p; uint64_t now = 1000;
  const uint32_t caps[] = { FIXED(5000, 3000), FIXED(9000, 3000), FIXED(20000, 3250) };
  printf("9 V contract\n");
  reset(&p);
  negotiate(&p, caps, 3, &now);
  CHECK(t.reg[0x2f] == 0x21, "receiver: 0x%02x", t.reg[0x2f]);
  CHECK(t.reg[0x2e] == 0x02, "header info: 0x%02x", t.reg[0x2e]);
  CHECK((last_obj[0] >> 28) == 2, "requested position %u", last_obj[0] >> 28);
  CHECK(((last_obj[0] >> 10) & 0x3ff) == 200 && (last_obj[0] & 0x3ff) == 200, "requested current 0x%08x", last_obj[0]);
  CHECK((last_header & 0x01e0) == 0x0040, "request header roles/revision 0x%04x", last_header);
  CHECK(t.transition_calls == 1 && t.transition_mv == 9000, "transition %d %u", t.transition_calls, t.transition_mv);
  CHECK(p.State == PdReady && t.contract_mv == 9000 && t.contract_ma == 2000, "contract %u mV %u mA state %d", t.contract_mv, t.contract_ma, p.State);
  CHECK(PdQuiet(&p), "a charger's contract leaves nothing timed");
  CHECK(p.TxId == 1, "MessageID after one message: %u", p.TxId);

  /* The source asks what the sink can take. */
  source_sends(8, NULL, 0, 1);
  PdService(&p, &hw, now += 5);
  CHECK(source_takes() == 4 && ((last_header >> 12) & 7) == 2, "Sink_Capabilities: header 0x%04x", last_header);
  CHECK(((last_obj[1] >> 10) & 0x3ff) * 50 == 9000 && (last_obj[1] & 0x3ff) * 10 == 2000, "second sink PDO 0x%08x", last_obj[1]);
  CHECK(((last_header >> 9) & 7) == 1, "second message carries MessageID 1: 0x%04x", last_header);
  PdService(&p, &hw, now += 2);
  CHECK(p.TxId == 2, "MessageID after two: %u", p.TxId);

  /* A retransmitted message is not answered twice. */
  src_id--; source_sends(8, NULL, 0, 1);
  PdService(&p, &hw, now += 5);
  CHECK(source_takes() == -1, "duplicate was answered");

  /* The source offers less (another port came into use): back to 5 V. */
  { const uint32_t less[] = { FIXED(5000, 2000) };
    t.transition_calls = 0;
    source_sends(1, less, 1, 1);
    PdService(&p, &hw, now += 5);
    CHECK(source_takes() == 2 && (last_obj[0] >> 28) == 1, "renegotiation request");
    CHECK(t.transition_calls == 1 && t.transition_mv == 5000, "stand by for the step down");
    PdService(&p, &hw, now += 2);
    source_sends(3, NULL, 0, 1); PdService(&p, &hw, now += 2);
    source_sends(6, NULL, 0, 1); PdService(&p, &hw, now += 30);
    CHECK(p.State == PdReady && t.contract_mv == 5000 && t.contract_ma == 2000, "second contract %u/%u", t.contract_mv, t.contract_ma); }

  /* Hard reset: contract gone, receiver back on, counters zero. */
  t.reg[0x2f] = 0; t.alert |= 0x0008;
  PdService(&p, &hw, now += 5);
  CHECK(p.State == PdWaitCaps && t.contract_mv == 0 && p.TxId == 0 && t.reg[0x2f] == 0x21, "after hard reset: state %d contract %u id %u rx 0x%02x", p.State, t.contract_mv, p.TxId, t.reg[0x2f]);
  CHECK(t.alert == 0, "alerts left: 0x%04x", t.alert);

  PdDetach(&p, &hw);
  CHECK(p.State == PdOff && t.reg[0x2f] == 0, "detach");
}

static void test_reject_and_swaps(void)
{
  PD_PORT p; uint64_t now = 5000;
  const uint32_t caps[] = { FIXED(5000, 3000) | DUAL_DATA, FIXED(9000, 2000) };
  printf("Reject, role swaps, soft reset\n");
  reset(&p);
  CHECK(PdAttach(&p, &hw, TRUE, now), "attach");
  CHECK((t.reg[0x19] & 1) == 1, "orientation bit for CC2");
  source_sends(1, caps, 2, 1);
  PdService(&p, &hw, now += 2);
  CHECK(source_takes() == 2, "request");
  PdService(&p, &hw, now += 2);
  source_sends(4, NULL, 0, 1);                      /* Reject */
  PdService(&p, &hw, now += 2);
  CHECK(p.State == PdWaitCaps && t.contract_calls == 1 && t.contract_mv == 0 && p.Rejects == 1, "reject: state %d calls %d", p.State, t.contract_calls);

  /* Second offer is taken. */
  source_sends(1, caps, 2, 1); PdService(&p, &hw, now += 2);
  CHECK(source_takes() == 2, "second request"); PdService(&p, &hw, now += 2);
  source_sends(3, NULL, 0, 1); PdService(&p, &hw, now += 2);
  source_sends(6, NULL, 0, 1); PdService(&p, &hw, now += 30);
  CHECK(p.State == PdReady && t.contract_mv == 9000, "contract after a reject");

  /* A dock: this end asks to be the host once the contract has settled. */
  PdService(&p, &hw, now += 100);
  CHECK(source_takes() == -1, "DR_Swap sent too early");
  CHECK(!PdQuiet(&p), "quiet with the DR_Swap still to send");
  PdService(&p, &hw, now += 300);
  CHECK(source_takes() == 9, "DR_Swap not sent: header 0x%04x", last_header);
  CHECK(!PdQuiet(&p), "quiet with the DR_Swap in flight");
  PdService(&p, &hw, now += 2);
  source_sends(3, NULL, 0, 0);                      /* Accept */
  PdService(&p, &hw, now += 2);
  CHECK(p.DataHost && t.reg[0x2e] == 0x0a, "host after Accept: %d, header info 0x%02x", p.DataHost, t.reg[0x2e]);
  PdService(&p, &hw, now += 1000);
  CHECK(source_takes() == -1, "asked for DR_Swap twice");
  CHECK(PdQuiet(&p), "quiet once the roles are settled");

  /* Requests this end refuses. */
  source_sends(10, NULL, 0, 0); PdService(&p, &hw, now += 2);
  CHECK(source_takes() == 4, "PR_Swap not rejected"); PdService(&p, &hw, now += 2);
  source_sends(11, NULL, 0, 0); PdService(&p, &hw, now += 2);
  CHECK(source_takes() == 4, "VCONN_Swap not rejected"); PdService(&p, &hw, now += 2);
  CHECK((last_header & 0x20) != 0, "header should carry the host role: 0x%04x", last_header);

  /* The partner swaps the data role back. */
  source_sends(9, NULL, 0, 1); PdService(&p, &hw, now += 2);
  CHECK(source_takes() == 3 && p.DataHost, "Accept sent, role changes after it is acknowledged");
  PdService(&p, &hw, now += 2);
  CHECK(!p.DataHost && t.reg[0x2e] == 0x02, "device again: %d 0x%02x", p.DataHost, t.reg[0x2e]);

  /* Soft reset: counters restart, the contract stands until new capabilities. */
  src_id = 0; source_sends(13, NULL, 0, 1); PdService(&p, &hw, now += 2);
  CHECK(source_takes() == 3 && ((last_header >> 9) & 7) == 0, "Accept of the soft reset with MessageID 0: 0x%04x", last_header);
  PdService(&p, &hw, now += 2);
  CHECK(p.State == PdWaitCaps && t.contract_mv == 9000, "after soft reset: state %d contract %u", p.State, t.contract_mv);
  source_sends(1, caps, 2, 1); PdService(&p, &hw, now += 2);
  CHECK(source_takes() == 2, "request after soft reset");
}

static void test_failures(void)
{
  PD_PORT p; uint64_t now = 9000;
  const uint32_t caps[] = { FIXED(5000, 3000), FIXED(9000, 2000) };
  printf("Timeouts and errors\n");
  reset(&p);
  PdAttach(&p, &hw, FALSE, now);
  source_sends(1, caps, 2, 1); PdService(&p, &hw, now += 2);
  /* The Request never got a GoodCRC. */
  t.tx_len = 0; t.alert |= 0x0010;
  PdService(&p, &hw, now += 5);
  CHECK(p.State == PdWaitCaps && p.TxFailures == 1 && p.TxId == 0, "failed request: state %d id %u", p.State, p.TxId);

  /* Accept arrives, PS_RDY never does. */
  source_sends(1, caps, 2, 1); PdService(&p, &hw, now += 2);
  source_takes(); PdService(&p, &hw, now += 2);
  source_sends(3, NULL, 0, 1); PdService(&p, &hw, now += 2);
  CHECK(p.State == PdWaitPsRdy, "waiting for PS_RDY");
  PdService(&p, &hw, now += 1200);
  CHECK(p.State == PdWaitCaps && t.contract_mv == 0, "PS_RDY timeout: state %d", p.State);

  /* A bus that stops answering changes nothing and is counted. */
  t.fail_bus = 1; PdService(&p, &hw, now += 5); t.fail_bus = 0;
  CHECK(p.BusErrors == 1 && p.State == PdWaitCaps, "bus error: %u state %d", p.BusErrors, p.State);

  /* A malformed frame (count and header disagree) is dropped. */
  source_sends(1, caps, 2, 1); t.rx[0] = 9; PdService(&p, &hw, now += 2);
  CHECK(source_takes() == -1 && t.alert == 0, "malformed frame answered or left pending");

  /* Service after detach does nothing. */
  PdDetach(&p, &hw); t.alert = 0x0004; t.transmits = 0;
  PdService(&p, &hw, now += 5);
  CHECK(t.transmits == 0 && t.alert == 0x0004, "serviced while off");
}

static void test_hard_reset_and_host_role(void)
{
  PD_PORT p; uint64_t now = 20000;
  /* Not dual-role data: PdService never asks for the host role itself. */
  const uint32_t caps[] = { FIXED(5000, 3000) | (1u << 26), FIXED(9000, 2000) };
  printf("Hard reset sent, host role asked\n");
  reset(&p);
  CHECK(!PdHardReset(&p, &hw, now), "hard reset while off");
  PdAttach(&p, &hw, FALSE, now);
  p.TxId = 5; p.LastRxId = 3;                        /* as after earlier traffic */
  t.transmits = 0;
  CHECK(PdHardReset(&p, &hw, now += 700), "hard reset refused");
  CHECK(t.reg[0x50] == 0x35 && p.HardResetsSent == 1 && p.State == PdWaitCaps, "hard reset: transmit 0x%02x", t.reg[0x50]);
  /* The controller reports it with both result bits and turns the receiver off. */
  t.tx_len = 0; t.reg[0x2f] = 0; t.alert |= 0x0050;
  PdService(&p, &hw, now += 2);
  CHECK(p.TxId == 0 && p.LastRxId == 0xFF && t.reg[0x2f] == 0x21 && t.alert == 0 && p.TxFailures == 0,
        "after hard reset: id %u rx %u detect 0x%02x failures %u", p.TxId, p.LastRxId, t.reg[0x2f], p.TxFailures);
  /* The source starts over: capabilities, contract. */
  src_id = 0;
  source_sends(1, caps, 2, 0); PdService(&p, &hw, now += 1200);
  CHECK(source_takes() == 2, "request after the source restarted");
  PdService(&p, &hw, now += 2);
  source_sends(3, NULL, 0, 0); PdService(&p, &hw, now += 2);
  source_sends(6, NULL, 0, 0); PdService(&p, &hw, now += 30);
  CHECK(p.State == PdReady && t.contract_mv == 9000, "contract after hard reset: state %d %u mV", p.State, t.contract_mv);

  /* Long after the contract PdService has not asked (the source is not dual-role). */
  PdService(&p, &hw, now += 1000);
  CHECK(source_takes() == -1 && !p.DataHost, "asked for the host role by itself");
  CHECK(PdAskDataHost(&p, &hw), "host role request refused");
  CHECK(source_takes() == 9, "expected DR_Swap");
  CHECK(!PdAskDataHost(&p, &hw), "asked twice");
  PdService(&p, &hw, now += 2);
  /* "Wait" is no refusal; "Reject" is one, until it is asked again. */
  source_sends(12, NULL, 0, 0); PdService(&p, &hw, now += 2);
  CHECK(!p.DrSwapRefused && p.Pending == 0 && !p.DataHost, "after Wait: refused %d pending %d", p.DrSwapRefused, p.Pending);
  CHECK(PdAskDataHost(&p, &hw) && source_takes() == 9, "expected DR_Swap after Wait");
  PdService(&p, &hw, now += 2);
  source_sends(4, NULL, 0, 0); PdService(&p, &hw, now += 2);
  CHECK(p.DrSwapRefused && p.Pending == 0 && !p.DataHost && p.State == PdReady, "after Reject: refused %d", p.DrSwapRefused);
  CHECK(PdAskDataHost(&p, &hw) && source_takes() == 9 && !p.DrSwapRefused, "expected DR_Swap after Reject");
  PdService(&p, &hw, now += 2);
  /* "Not supported" is a refusal too, and so is no answer within half a second. */
  source_sends(16, NULL, 0, 0); PdService(&p, &hw, now += 2);
  CHECK(p.DrSwapRefused && p.Pending == 0 && PdQuiet(&p), "after Not_Supported: refused %d pending %d", p.DrSwapRefused, p.Pending);
  CHECK(PdAskDataHost(&p, &hw) && source_takes() == 9, "expected DR_Swap after Not_Supported");
  PdService(&p, &hw, now += 2);
  PdService(&p, &hw, now += 400);
  CHECK(!p.DrSwapRefused && !PdQuiet(&p), "gave up after 400 ms");
  PdService(&p, &hw, now += 200);
  CHECK(p.DrSwapRefused && p.Pending == 0 && PdQuiet(&p) && p.State == PdReady, "no answer: refused %d pending %d", p.DrSwapRefused, p.Pending);
  CHECK(PdAskDataHost(&p, &hw) && source_takes() == 9 && !p.DrSwapRefused, "expected DR_Swap after no answer");
  PdService(&p, &hw, now += 2);
  source_sends(3, NULL, 0, 0); PdService(&p, &hw, now += 2);
  CHECK(p.DataHost && t.reg[0x2e] == 0x0A, "host role: %u header info 0x%02x", p.DataHost, t.reg[0x2e]);
  CHECK(!PdAskDataHost(&p, &hw), "asked while already host");
  CHECK(!p.DrSwapRefused, "refused although it accepted");
}

static void test_stale_alerts(void)
{
  PD_PORT p; uint64_t now = 1000; UINT8 id;
  const uint32_t caps[] = { FIXED(5000, 3000), FIXED(9000, 3000) };
  printf("Alert bits that mean nothing here\n");
  reset(&p);
  negotiate(&p, caps, 2, &now);
  CHECK(p.State == PdReady && PdQuiet(&p), "contract");
  id = p.TxId;
  /* A transmit result with nothing sent, and a power status change. */
  t.alert = 0x0042; PdService(&p, &hw, now += 3);
  CHECK(t.alert == 0 && !p.Worked && p.TxId == id && p.State == PdReady, "stale bits: alert 0x%04x worked %d id %u", t.alert, p.Worked, p.TxId);
  /* The same bits again, as if they would not clear: no second write. */
  t.alert = 0x0042; PdService(&p, &hw, now += 3);
  CHECK(t.alert == 0x0042 && !p.Worked && p.TxId == id, "stuck bits written again: 0x%04x", t.alert);
  /* A message still gets through next to them. */
  source_sends(8, NULL, 0, 1); t.alert |= 0x0042;   /* Get_Sink_Cap */
  PdService(&p, &hw, now += 3);
  CHECK(p.Worked && source_takes() == 4, "message next to stuck bits");
  PdService(&p, &hw, now += 2);                     /* its transmit result counts */
  CHECK(p.TxId == ((id + 1) & 7), "MessageID after the answer: %u", p.TxId);
  PdDetach(&p, &hw);
}

static void test_lost_reads(void)
{
  PD_PORT p; uint64_t now = 1000;
  const uint32_t caps[] = { FIXED(5000, 3000), FIXED(9000, 3000) };
  const int regs[] = { 0x30, 0x32, 0x34 };
  printf("Failed reads of a message, PS_RDY that never comes\n");
  for (int i = 0; i < 3; i++) {
    for (int n = 1; n <= 2; n++) {                 /* read again by a later PdService */
      reset(&p);
      CHECK(PdAttach(&p, &hw, FALSE, now), "attach");
      source_sends(1, caps, 2, 1);
      t.fail_reg = regs[i]; t.fail_count = n;
      for (int k = 0; k < n; k++) {
        PdService(&p, &hw, now += 2);
        CHECK((t.alert & 4) && source_takes() == -1, "reg 0x%02x: the message was dropped", regs[i]);
      }
      PdService(&p, &hw, now += 2);
      CHECK(source_takes() == 2 && !(t.alert & 4) && p.CapsSeen == 1 && p.RxReadFails == 0, "reg 0x%02x: no Request after %d failed reads", regs[i], n);
    }
    reset(&p);                                     /* given up, the buffer is free again */
    CHECK(PdAttach(&p, &hw, FALSE, now), "attach");
    source_sends(1, caps, 2, 1);
    t.fail_reg = regs[i]; t.fail_count = 3;
    for (int k = 0; k < 3; k++) PdService(&p, &hw, now += 2);
    CHECK(!(t.alert & 4) && p.BusErrors == 3, "reg 0x%02x: still waiting after three", regs[i]);
    source_sends(1, caps, 2, 1);
    PdService(&p, &hw, now += 2);
    CHECK(source_takes() == 2, "reg 0x%02x: no Request for the next offer", regs[i]);
  }

  /* Accept, then nothing: the input goes back to 5 V, before a first contract too. */
  reset(&p);
  CHECK(PdAttach(&p, &hw, FALSE, now), "attach");
  source_sends(1, caps, 2, 1); PdService(&p, &hw, now += 2);
  CHECK(source_takes() == 2, "request"); PdService(&p, &hw, now += 2);
  source_sends(3, NULL, 0, 1); PdService(&p, &hw, now += 2);
  CHECK(p.State == PdWaitPsRdy && t.contract_calls == 0, "accepted: state %d", p.State);
  t.contract_mv = 1;
  PdService(&p, &hw, now += 1100);
  CHECK(p.State == PdWaitCaps && t.contract_calls == 1 && t.contract_mv == 0, "no PS_RDY: state %d calls %d", p.State, t.contract_calls);
}

int main(void)
{
  test_choose();
  test_contract();
  test_reject_and_swaps();
  test_failures();
  test_hard_reset_and_host_role();
  test_stale_alerts();
  test_lost_reads();
  printf(failures ? "%d check(s) FAILED\n" : "all checks passed\n", failures);
  return failures != 0;
}
