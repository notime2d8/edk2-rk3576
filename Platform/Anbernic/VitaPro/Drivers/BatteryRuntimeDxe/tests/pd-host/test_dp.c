// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// UsbPdDpSrc.c against a simulated TCPCI controller with a DisplayPort
// adapter behind it. `make && ./dp-test`.

#include <stdio.h>
#include <string.h>
#include "../../UsbPdDpSrc.h"
#include "../../../../../../../Silicon/Rockchip/RK3576/Library/Rk3576Fusb302Lib/UsbPdDp.h"

#define QLEN 16

static struct {
    uint8_t reg[256];
    uint16_t alert;
    uint64_t now;
    int fail_reads;         // every read fails
    int vbus_cycles;
    int vbus_on;
    // what the adapter is
    int answers_caps;       // sends a Request to Source_Capabilities
    int ignore_caps;        // ...but only after this many (its controller still starting)
    int no_goodcrc;         // 1: no Power Delivery at all (a USB stick): nothing is acknowledged
                            // 2: gave up on it: listens again 0.5 s after VBUS came back
    uint64_t listens_at;
    int needs_vbus_cycle;   // only after VBUS went away once
    int modal;
    uint32_t mode_vdo;
    uint32_t status_vdo;
    int attention_after_config;
    int busy_once;
    int expect_sink;        // our messages must carry the sink power role
    int ask_sink_cap_at;    // send Get_Sink_Cap after this VDM command
    int new_caps_at;        // send Source_Capabilities after this VDM command
    int sink_caps;          // Sink_Capabilities messages received
    uint32_t deferred_vdm;  // a request of ours the partner answers after its own question
    int collide_at;         // our VDM with this command is discarded once: the partner's
                            // Get_Source_Cap went out at the same moment
    int hard_reset_at;      // sends Hard Reset once instead of answering this VDM command
    // protocol checks
    int last_tx_id;         // MessageID of our last message, -1 none
    int id_errors;
    int partner_id;
    // received from us
    int caps, accepts, ps_rdys, rejects, naks;
    uint16_t tx_hdr[64];
    uint32_t tx_obj0[64];
    int tx_n;
    // queue to us
    struct { uint16_t hdr; uint32_t obj[7]; uint8_t frame; } q[QLEN];
    int qhead, qtail;
    int rx_loaded;
} t;

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)

static void load_rx(void)
{
    if (t.rx_loaded || t.qhead == t.qtail || !(t.reg[0x2F] & 1))
        return;
    uint16_t h = t.q[t.qhead].hdr;
    int n = (h >> 12) & 7;
    t.reg[0x30] = (uint8_t)(3 + 4 * n);
    t.reg[0x31] = t.q[t.qhead].frame;
    t.reg[0x32] = (uint8_t)h;
    t.reg[0x33] = (uint8_t)(h >> 8);
    for (int i = 0; i < n; i++)
        memcpy(&t.reg[0x34 + 4 * i], &t.q[t.qhead].obj[i], 4);
    t.qhead = (t.qhead + 1) % QLEN;
    t.rx_loaded = 1;
    t.alert |= 0x0004;
}

static void partner_sends_frame(uint32_t type, const uint32_t *obj, int n, int id, uint8_t frame)
{
    // A sink and UFP at PD 2.0.
    t.q[t.qtail].hdr = (uint16_t)(type | (1u << 6) | ((unsigned)(id & 7) << 9) | ((unsigned)n << 12));
    for (int i = 0; i < n; i++)
        t.q[t.qtail].obj[i] = obj[i];
    t.q[t.qtail].frame = frame;
    t.qtail = (t.qtail + 1) % QLEN;
    load_rx();
}

static void partner_sends(uint32_t type, const uint32_t *obj, int n)
{
    partner_sends_frame(type, obj, n, t.partner_id, 0);
    t.partner_id = (t.partner_id + 1) & 7;
}

static void answer_vdm(uint32_t v)
{
    uint32_t ans[7];
    uint32_t cmd = v & 0x1F, svid = v >> 16, ct = (v >> 6) & 3;
    if (ct == UPD_VDM_NAK) { t.naks++; return; }
    if (ct != UPD_VDM_REQ)
        return;
    if (t.hard_reset_at == (int)cmd) {
        t.hard_reset_at = 0;
        t.needs_vbus_cycle = 1;
        t.reg[0x2F] = 0;        // the controller stops receiving
        t.alert |= 0x0008;
        return;
    }
    if (t.busy_once) {
        t.busy_once = 0;
        ans[0] = UpdVdmHeader(svid, cmd, (v >> 8) & 7, UPD_VDM_BUSY);
        partner_sends(PD_DATA_VENDOR_DEF, ans, 1);
        return;
    }
    if (t.ask_sink_cap_at == (int)cmd) {
        // First its own question; the answer to ours follows ours to it.
        t.ask_sink_cap_at = 0;
        t.deferred_vdm = v;
        partner_sends(PD_CTRL_GET_SINK_CAP, NULL, 0);
        return;
    }
    if (t.new_caps_at == (int)cmd) {
        ans[0] = UPD_PDO_USB_COMM | (100u << 10) | 300u;
        partner_sends(PD_DATA_SOURCE_CAP, ans, 1);
        return;
    }
    ans[0] = UpdVdmHeader(svid, cmd, (v >> 8) & 7, UPD_VDM_ACK);
    switch (cmd) {
    case UPD_VDM_DISC_IDENT:
        ans[1] = t.modal ? (1u << 26) | 0x1234 : 0x1234;
        ans[2] = 0; ans[3] = 0;
        partner_sends(PD_DATA_VENDOR_DEF, ans, 4);
        break;
    case UPD_VDM_DISC_SVID:
        ans[1] = 0xFF010000u;
        partner_sends(PD_DATA_VENDOR_DEF, ans, 2);
        break;
    case UPD_VDM_DISC_MODES:
        ans[1] = t.mode_vdo;
        partner_sends(PD_DATA_VENDOR_DEF, ans, 2);
        break;
    case UPD_VDM_ENTER_MODE:
        partner_sends(PD_DATA_VENDOR_DEF, ans, 1);
        break;
    case UPD_VDM_DP_STATUS:
        ans[1] = t.status_vdo;
        partner_sends(PD_DATA_VENDOR_DEF, ans, 2);
        break;
    case UPD_VDM_DP_CONFIG:
        partner_sends(PD_DATA_VENDOR_DEF, ans, 1);
        if (t.attention_after_config) {
            ans[0] = UpdVdmHeader(UPD_SVID_DP, UPD_VDM_ATTENTION, 1, UPD_VDM_REQ);
            ans[1] = UPD_DP_CON_UFP_D | UPD_DP_STATUS_HPD;
            partner_sends(PD_DATA_VENDOR_DEF, ans, 2);
        }
        break;
    }
}

static void partner_takes(uint16_t h, const uint32_t *obj)
{
    int n = (h >> 12) & 7, type = h & 0x1F, id = (h >> 9) & 7;
    uint32_t ans[7];

    if (t.last_tx_id >= 0 && id != ((t.last_tx_id + 1) & 7))
        t.id_errors++;
    t.last_tx_id = id;
    // source (or sink when asked), DFP, PD 2.0
    if ((h & ((1u << 5) | (1u << 8) | (3u << 6))) != ((1u << 5) | (t.expect_sink ? 0 : (1u << 8)) | (1u << 6)))
        t.id_errors++;
    if (t.tx_n < 64) {
        t.tx_hdr[t.tx_n] = h;
        t.tx_obj0[t.tx_n++] = n ? obj[0] : 0;
    }
    if (n == 0) {
        if (type == PD_CTRL_ACCEPT) t.accepts++;
        if (type == PD_CTRL_PS_RDY) t.ps_rdys++;
        if (type == PD_CTRL_REJECT) t.rejects++;
        return;
    }
    if (type == PD_DATA_SINK_CAP) {
        t.sink_caps++;
        if (t.deferred_vdm) {
            uint32_t v = t.deferred_vdm;
            t.deferred_vdm = 0;
            answer_vdm(v);
        }
        return;
    }
    if (type == PD_DATA_SOURCE_CAP) {
        t.caps++;
        if (t.answers_caps && t.caps > t.ignore_caps && !(t.needs_vbus_cycle && t.vbus_cycles == 0)) {
            // position 1, 500 mA operating and maximum
            ans[0] = (1u << 28) | (50u << 10) | 50u;
            partner_sends(PD_DATA_REQUEST, ans, 1);
        }
        return;
    }
    if (type != PD_DATA_VENDOR_DEF)
        return;
    answer_vdm(obj[0]);
}

static BOOLEAN rd(void *c, UINT8 r, UINT8 *d, UINTN n)
{
    (void)c;
    if (t.fail_reads)
        return FALSE;
    t.now += 80;
    if (r == 0x10 && n == 2) {
        d[0] = (uint8_t)t.alert;
        d[1] = (uint8_t)(t.alert >> 8);
        return TRUE;
    }
    memcpy(d, &t.reg[r], n);
    return TRUE;
}

static BOOLEAN wr(void *c, UINT8 r, const UINT8 *d, UINTN n)
{
    (void)c;
    t.now += 80;
    if (r == 0x10 && n == 2) {
        uint16_t clr = (uint16_t)(d[0] | (d[1] << 8));
        t.alert &= (uint16_t)~clr;
        if (clr & 0x0004) {
            t.rx_loaded = 0;
            load_rx();
        }
        return TRUE;
    }
    memcpy(&t.reg[r], d, n);
    if (r == 0x2F)
        load_rx();
    if (r == 0x50) {
        uint16_t h = (uint16_t)(t.reg[0x52] | (t.reg[0x53] << 8));
        uint32_t obj[7];
        memcpy(obj, &t.reg[0x54], sizeof(obj));
        if (t.rx_loaded) {
            // A controller holding a received message transmits nothing.
            t.alert |= 0x0020;
            return TRUE;
        }
        if (t.collide_at && (h & 0x1F) == PD_DATA_VENDOR_DEF && (int)(obj[0] & 0x1F) == t.collide_at) {
            t.collide_at = 0;
            t.alert |= 0x0020;
            partner_sends(PD_CTRL_GET_SOURCE_CAP, NULL, 0);
            return TRUE;
        }
        if (t.reg[0x51] != 2 + 4 * ((h >> 12) & 7))
            t.id_errors++;
        if (t.no_goodcrc == 1 || (t.no_goodcrc == 2 && (t.vbus_cycles == 0 || t.now < t.listens_at))) {
            t.alert |= 0x0010;
            return TRUE;
        }
        t.alert |= 0x0040;
        partner_takes(h, obj);
    }
    return TRUE;
}

static UINT64 now_us(void *c) { (void)c; t.now += 20; return t.now; }
static void delay_us(void *c, UINT32 us) { (void)c; t.now += us; }
static void vbus_set(void *c, BOOLEAN on)
{
    (void)c;
    if (!on && t.vbus_on) {
        t.vbus_cycles++;
        t.last_tx_id = -1;      // the adapter starts over
        t.partner_id = 0;
    }
    if (on && !t.vbus_on)
        t.listens_at = t.now + 500000;
    t.vbus_on = on;
}

static const PD_DP_HW hw = { rd, wr, now_us, delay_us, vbus_set, NULL, 0, 0 };
static const PD_DP_HW hw_no_vbus = { rd, wr, now_us, delay_us, NULL, NULL, 0, 0 };

static void adapter(void)
{
    memset(&t, 0, sizeof(t));
    t.vbus_on = 1;
    t.answers_caps = 1;
    t.modal = 1;
    // UFP_D capable, a receptacle, pin assignments C and D, DP 1.3 signalling
    t.mode_vdo = UPD_DP_CAP_UFP_D | (1u << 2) | UPD_DP_CAP_RECEPTACLE | ((UPD_DP_PIN_C | UPD_DP_PIN_D) << 16);
    t.status_vdo = UPD_DP_CON_UFP_D | UPD_DP_STATUS_HPD;
    t.last_tx_id = -1;
    t.reg[0x1C] = 0x60;
}

static void test_enter(void)
{
    PD_DP_PORT p;

    adapter();
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Step == PdDpStepConfigured && p.Configured && p.Live && p.Contract);
    CHECK(p.PinName == 'D' && p.Hpd);
    CHECK(t.caps == 1 && t.accepts == 1 && t.ps_rdys == 1 && t.id_errors == 0);
    CHECK(t.reg[0x2E] == 0x0B && t.reg[0x2F] == 0x21);
    CHECK((t.reg[0x1C] & 1) == 0 && (t.reg[0x1C] & 0x60) == 0x60);
    CHECK(t.reg[0x12] == 0x7C && t.reg[0x13] == 0x04);
    CHECK(p.Pdo == (UPD_PDO_USB_COMM | (100u << 10) | 90u));
    CHECK(p.ConfigVdo == ((1u << 2) | (1u << 1) | (UPD_DP_PIN_D << 8)));
    CHECK(!(t.alert & 0x0004) && t.vbus_cycles == 0);
    CHECK(t.now < 1000000);

    // A captive-plug adapter with pin C only, VCONN powered, HPD later.
    adapter();
    t.mode_vdo = UPD_DP_CAP_UFP_D | (UPD_DP_PIN_C << 8);
    t.status_vdo = UPD_DP_CON_UFP_D;
    t.attention_after_config = 1;
    PdDpEnter(&p, &hw, TRUE, 900);
    CHECK(p.Configured && p.PinName == 'C' && p.Hpd && p.Attentions == 1);
    CHECK((t.reg[0x1C] & 1) == 1);

    // No monitor behind the adapter: configured, HPD low after the wait.
    adapter();
    t.status_vdo = UPD_DP_CON_UFP_D;
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Configured && !p.Hpd && t.now > 2000000 && t.now < 3000000);

    // The same under the OS (BatteryRuntimeDxe mDpHwRuntime): no VBUS cycle,
    // a 1 ms HPD wait, so the whole entry stays well under a second.
    {
        static const PD_DP_HW hw_rt = { rd, wr, now_us, delay_us, NULL, NULL, 1000, 0 };
        adapter();
        t.status_vdo = UPD_DP_CON_UFP_D;
        PdDpEnter(&p, &hw_rt, FALSE, 900);
        CHECK(p.Configured && !p.Hpd && p.Live && t.now < 500000);
    }

    // BUSY once is asked again.
    adapter();
    t.busy_once = 1;
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Configured && t.id_errors == 0);

    // The partner asks for the capabilities at the very moment Discover
    // Identity goes out: ours is discarded, theirs is answered (and the
    // Request that follows), then ours is sent again.
    adapter();
    t.collide_at = UPD_VDM_DISC_IDENT;
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Configured && p.Contract && t.id_errors == 0);
    CHECK(t.caps == 2 && t.accepts == 2 && t.ps_rdys == 2 && p.TxFailures == 1);
}

static void test_not_entered(void)
{
    PD_DP_PORT p;

    // A USB disk: no Power Delivery at all. VBUS is cycled once, then given up.
    adapter();
    t.answers_caps = 0;
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Step == PdDpStepPdInit && !p.Configured && !p.Contract && p.VbusCycled);
    CHECK(t.vbus_cycles == 1 && t.vbus_on && !p.Live && t.reg[0x2F] == 0 && t.reg[0x12] == 0);
    CHECK(t.now < 6000000);

    // The same without a VBUS switch.
    adapter();
    t.answers_caps = 0;
    PdDpEnter(&p, &hw_no_vbus, FALSE, 900);
    CHECK(p.Step == PdDpStepPdInit && !p.VbusCycled && t.vbus_cycles == 0);

    // An adapter that gave up during the boot menu: answers after VBUS came back.
    adapter();
    t.needs_vbus_cycle = 1;
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Configured && p.VbusCycled && t.vbus_cycles == 1 && t.id_errors == 0);

    // Hard Reset during the discovery: from the start, after VBUS went away.
    adapter();
    t.hard_reset_at = UPD_VDM_DISC_SVID;
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Configured && p.Contract && p.HardResets == 1 && t.vbus_cycles == 1 && t.id_errors == 0);

    // The same without a VBUS switch: given up, nothing left on.
    adapter();
    t.hard_reset_at = UPD_VDM_DISC_SVID;
    PdDpEnter(&p, &hw_no_vbus, FALSE, 900);
    CHECK(!p.Configured && !p.Contract && !p.Live && t.reg[0x12] == 0);

    // A PD charger-like partner without modal operation.
    adapter();
    t.modal = 0;
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Step == PdDpStepContract && p.Contract && !p.Configured && p.IdHeader == 0x1234);

    // DisplayPort source only (not UFP_D): no usable mode.
    adapter();
    t.mode_vdo = 2u | ((UPD_DP_PIN_C | UPD_DP_PIN_D) << 16) | UPD_DP_CAP_RECEPTACLE;
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Step == PdDpStepSvid && !p.Configured);

    // Hot-plug under the OS (BatteryRuntimeDxe mDpHwHot): four offers, not
    // ten, to a USB stick that acknowledges none of them; about 0.6 s
    // instead of 1.6 s.
    {
        static const PD_DP_HW hw_hot = { rd, wr, now_us, delay_us, NULL, NULL, 1000, 4 };
        adapter();
        t.answers_caps = 0;
        t.no_goodcrc = 1;
        PdDpEnter(&p, &hw_hot, FALSE, 900);
        CHECK(p.Step == PdDpStepPdInit && !p.Contract && !p.Live && p.CapsSent == 4 && p.TxFailures == 4);
        CHECK(t.now > 550000 && t.now < 800000);
        adapter();
        t.answers_caps = 0;
        t.no_goodcrc = 1;
        PdDpEnter(&p, &hw_no_vbus, FALSE, 900);
        CHECK(p.CapsSent == 10 && t.now > 1400000 && t.now < 1800000);
        // A PD sink that acknowledges but never asks: four waits for a Request.
        adapter();
        t.answers_caps = 0;
        PdDpEnter(&p, &hw_hot, FALSE, 900);
        CHECK(t.caps == 4 && !p.Contract && t.now < 400000);
        // An adapter whose controller misses the first two offers still
        // enters within the four.
        adapter();
        t.ignore_caps = 2;
        PdDpEnter(&p, &hw_hot, FALSE, 900);
        CHECK(p.Configured && p.Contract && t.caps == 3 && t.id_errors == 0);
    }

    // The handover to Windows: a USB stick costs three offers, one VBUS
    // cycle and six more; an adapter whose receiver was off comes back with
    // the cycle.
    adapter();
    t.no_goodcrc = 1;
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(!p.Contract && !p.Live && t.vbus_cycles == 1 && t.vbus_on && p.CapsSent == 9);
    CHECK(t.now > 1500000 && t.now < 1800000);
    adapter();
    t.no_goodcrc = 2;
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Configured && p.Contract && t.vbus_cycles == 1 && t.id_errors == 0);

    // The controller does not answer.
    adapter();
    t.fail_reads = 1;
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Step == PdDpStepNone && !p.Live && p.BusErrors != 0);
}

static void test_service(void)
{
    PD_DP_PORT p;
    uint32_t obj[2];
    int before, rdys;

    adapter();
    PdDpEnter(&p, &hw, FALSE, 900);
    CHECK(p.Configured && p.Hpd);

    // HPD goes low, then high with IRQ: two Attentions, both read.
    obj[0] = UpdVdmHeader(UPD_SVID_DP, UPD_VDM_ATTENTION, 1, UPD_VDM_REQ);
    obj[1] = UPD_DP_CON_UFP_D;
    partner_sends(PD_DATA_VENDOR_DEF, obj, 2);
    obj[1] = UPD_DP_CON_UFP_D | UPD_DP_STATUS_HPD | UPD_DP_STATUS_IRQ_HPD;
    partner_sends(PD_DATA_VENDOR_DEF, obj, 2);
    CHECK(t.alert & 0x0004);
    before = t.tx_n;
    PdDpService(&p, &hw);
    CHECK(p.Hpd && p.Attentions == 2 && !(t.alert & 0x0004) && t.tx_n == before);
    CHECK(p.StatusVdo == (UPD_DP_CON_UFP_D | UPD_DP_STATUS_HPD | UPD_DP_STATUS_IRQ_HPD));

    // A retransmission (same MessageID) is dropped, a cable message too.
    obj[1] = UPD_DP_CON_UFP_D;
    partner_sends_frame(PD_DATA_VENDOR_DEF, obj, 2, (t.partner_id + 7) & 7, 0);
    partner_sends_frame(PD_DATA_VENDOR_DEF, obj, 2, t.partner_id, 1);
    PdDpService(&p, &hw);
    CHECK(p.Hpd && p.Attentions == 2 && !(t.alert & 0x0004));

    // Get_Source_Cap, then the Request it leads to.
    before = t.caps;
    rdys = t.ps_rdys;
    partner_sends(PD_CTRL_GET_SOURCE_CAP, NULL, 0);
    PdDpService(&p, &hw);
    PdDpService(&p, &hw);
    CHECK(t.caps == before + 1);
    CHECK(t.ps_rdys == rdys + 1 && p.Contract && t.id_errors == 0);

    // Swaps are refused, the partner's own discovery gets NAK.
    before = t.rejects;
    partner_sends(PD_CTRL_DR_SWAP, NULL, 0);
    PdDpService(&p, &hw);
    partner_sends(PD_CTRL_PR_SWAP, NULL, 0);
    PdDpService(&p, &hw);
    obj[0] = UpdVdmHeader(UPD_SVID_PD, UPD_VDM_DISC_IDENT, 0, UPD_VDM_REQ);
    partner_sends(PD_DATA_VENDOR_DEF, obj, 1);
    PdDpService(&p, &hw);
    CHECK(t.rejects == before + 2 && t.naks == 1 && p.Configured);

    // Soft_Reset: Accept is message 0, the capabilities 1, and the new
    // contract follows; the mode stays.
    t.partner_id = 0;
    t.last_tx_id = -1;
    before = t.tx_n;
    partner_sends(PD_CTRL_SOFT_RESET, NULL, 0);
    PdDpService(&p, &hw);
    CHECK(p.SoftResets == 1 && t.tx_n >= before + 2);
    CHECK((t.tx_hdr[before] & 0x1F) == PD_CTRL_ACCEPT && ((t.tx_hdr[before] >> 9) & 7) == 0);
    CHECK((t.tx_hdr[before + 1] & 0x1F) == PD_DATA_SOURCE_CAP && ((t.tx_hdr[before + 1] >> 9) & 7) == 1);
    PdDpService(&p, &hw);
    CHECK(p.Contract && p.Configured && t.id_errors == 0);

    // Hard Reset: the mode is gone, the receiver stays on.
    t.reg[0x2F] = 0;                    // a TCPCI controller turns it off itself
    t.alert |= 0x0008;
    PdDpService(&p, &hw);
    CHECK(p.HardResets == 1 && !p.Configured && !p.Hpd && p.Live && t.reg[0x2F] == 0x21);
    CHECK(!(t.alert & 0x0008));

    // Nothing pending: no bus writes.
    before = t.tx_n;
    PdDpService(&p, &hw);
    CHECK(t.tx_n == before);

    // The late result of a transmission nobody waited for is cleared, so
    // the ALERT line is released.
    t.alert |= 0x0010;
    PdDpService(&p, &hw);
    CHECK(t.alert == 0);

    PdDpStop(&p, &hw);
    CHECK(!p.Live && t.reg[0x2F] == 0 && t.reg[0x12] == 0 && t.reg[0x13] == 0);
    t.alert |= 0x0004;
    PdDpService(&p, &hw);
    CHECK(t.alert & 0x0004);            // not live: left alone

    // VCONN goes off with the port.
    adapter();
    PdDpEnter(&p, &hw, TRUE, 900);
    CHECK(t.reg[0x1C] & 1);
    PdDpStop(&p, &hw);
    CHECK((t.reg[0x1C] & 1) == 0 && (t.reg[0x1C] & 0x60) == 0x60);
}

/* A dock: the sink engine has the receiver on already. */
static void dock(void)
{
    adapter();
    t.expect_sink = 1;
    t.reg[0x2E] = 0x0A; t.reg[0x2F] = 0x21; t.reg[0x12] = 0x7C; t.reg[0x13] = 0x04;
}

static void test_sink(void)
{
    PD_DP_PORT p;
    const uint32_t sink_cap[2] = { (100u << 10) | 300u, (180u << 10) | 200u };
    uint8_t tx, rx;

    // A dock that charges the Vita: the contract and the host data role
    // exist already; MessageIDs carry on from the sink engine's.
    dock();
    t.last_tx_id = 2;       // the sink engine's last message was number 2
    t.partner_id = 5;
    tx = 3; rx = 4;
    t.ask_sink_cap_at = UPD_VDM_DISC_SVID;
    PdDpEnterAsSink(&p, &hw, &tx, &rx, sink_cap, 2);
    CHECK(p.Configured && p.Step == PdDpStepConfigured && p.PinName == 'D' && p.Hpd && p.SinkRole);
    CHECK(!p.Live && p.Contract && p.HardResets == 0 && t.id_errors == 0);
    CHECK(t.sink_caps == 1 && t.caps == 0 && t.accepts == 0);
    // six requests and the Sink_Capabilities went out: 3 + 7 = 10, modulo 8
    CHECK(tx == 2 && rx == ((t.partner_id + 7) & 7));
    // nothing of the receiver's set-up was touched, VBUS never switched
    CHECK(t.reg[0x2E] == 0x0A && t.reg[0x2F] == 0x21 && t.reg[0x12] == 0x7C && t.vbus_cycles == 0);
    CHECK(!(t.alert & 0x0004));

    // First message ever from this end (no MessageID seen yet from the partner).
    dock();
    tx = 0; rx = 0xFF;
    PdDpEnterAsSink(&p, &hw, &tx, &rx, sink_cap, 2);
    CHECK(p.Configured && tx == 6 && t.id_errors == 0);

    // The source offers again in the middle: stop, the sink engine starts over.
    dock();
    tx = 1; rx = 0xFF;
    t.new_caps_at = UPD_VDM_ENTER_MODE;
    PdDpEnterAsSink(&p, &hw, &tx, &rx, sink_cap, 2);
    CHECK(!p.Configured && !p.Contract && p.Step == PdDpStepModes);

    // Hard Reset in the middle is reported.
    dock();
    tx = 0; rx = 0xFF;
    t.modal = 1;
    t.alert |= 0x0008;
    PdDpEnterAsSink(&p, &hw, &tx, &rx, sink_cap, 2);
    CHECK(!p.Configured && p.HardResets == 1);
}

int main(void)
{
    test_enter();
    test_not_entered();
    test_service();
    test_sink();
    printf(failures ? "%d checks FAILED\n" : "all checks passed\n", failures);
    return failures != 0;
}
