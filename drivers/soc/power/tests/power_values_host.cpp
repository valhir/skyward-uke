// SPDX-License-Identifier: BSD-2-Clause-Patent
// Offline ASan/UBSan host tests for MuyuPowerValues.h:
// - muyu single-cell 8850 mAh bounds & validation
// - CurrentSignTracker auto-detection (discharge-positive and charge-positive)
// - AdapterKind classification, PowerTelemetryData, Reserve low-battery & weak-adapter policy
#include "MuyuPowerValues.h"
#include <cstdio>
#include <cstring>

static int failures = 0;
#define CHECK(c)                                                        \
    do {                                                                \
        if (!(c)) {                                                     \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);    \
            ++failures;                                                 \
        }                                                               \
    } while (0)

using namespace muyupower;

namespace {

PbmState makeQtiState(int32_t status, int32_t socCenti, int32_t voltUv, int32_t currUa,
                      bool online, int32_t vbusUv = 0, int32_t ibusUa = 0, uint32_t adap = 0)
{
    PbmState b = {};
    pagani_bm_init(&b);
    b.layout = PbmLayoutQti;
    auto set = [&](int f, int32_t val) {
        b.value[f] = val;
        b.valid |= pagani_bm_bit(f);
    };
    set(PbmStatus, status);
    set(PbmPresent, 1);
    set(PbmCapacity, socCenti);
    set(PbmVoltage, voltUv);
    set(PbmCurrent, currUa);
    set(PbmTemperature, 2920);
    set(PbmChargeCounter, 7963000);
    set(PbmDesign, 8850000);
    set(PbmFull, 8700000);
    set(PbmCycles, 15);
    set(PbmTimeToEmpty, 14400);
    set(PbmTimeToFull, 1800);
    set(PbmUsbOnline, online ? 1 : 0);
    if (online) {
        set(PbmUsbVoltage, vbusUv);
        set(PbmUsbCurrent, ibusUa);
        set(PbmUsbAdapter, int32_t(adap));
        set(PbmUsbCurrentMax, 3000000);
        set(PbmUsbInputLimit, 2000000);
    }
    return b;
}

void testMuyuBoundsAndTelemetry()
{
    CurrentSignTracker sign;
    sign.configure(CurrentSignMode::DischargePositive);
    PortHint port;

    // 99% at 4410 mV, 7963 mAh (matches dumpsys-battery.txt), discharging 1200 mA
    PbmState b = makeQtiState(2, 9900, 4410000, 1200000, false);
    PowerValues p = mapPower(b, port, sign, false);
    CHECK(p.valid && p.installed && !p.online && !p.charging);
    CHECK(p.percent == 99 && p.voltageMv == 4410 && p.rawMah == 7963);
    CHECK(p.designMah == 8850 && p.fullMah == 8700 && p.cycles == 15);
    CHECK(p.amperageMa == -1200);
    CHECK(p.toEmpty == 240 && p.toFull == kTimeUnknown);
    CHECK(p.batteryPowerMw == -5292 && p.systemLoadMw == 5292);

    // Out-of-bounds voltage (5200 mV > 4800 mV) rejected
    PbmState badV = makeQtiState(2, 9900, 5200000, 1200000, false);
    CHECK(!mapPower(badV, port, sign, false).valid);

    // Out-of-bounds capacity (16000 mAh > 15000 mAh) rejected
    PbmState badCap = makeQtiState(2, 9900, 4410000, 1200000, false);
    badCap.value[PbmFull] = 16000000;
    CHECK(!mapPower(badCap, port, sign, false).valid);

    // Negative raw SoC (-10 centi-percent) must be rejected before rounding
    PbmState negSoc = makeQtiState(2, -10, 4410000, 1200000, false);
    CHECK(!mapPower(negSoc, port, sign, false).valid);
}

void testCurrentSignAutoDetect()
{
    CurrentSignTracker sign;
    sign.configure(CurrentSignMode::Auto);
    PortHint port;

    // Below 50 mA threshold should not lock sign
    sign.observe(1, 20000);
    CHECK(!sign.locked);

    // QTI standard: status=1 (charging) with negative raw current -> DischargePositive
    sign.observe(1, -2500000);
    CHECK(sign.locked && !sign.chargePositive);
    PbmState b = makeQtiState(1, 6000, 4000000, -2500000, true, 9000000, 1500000, 6u);
    PowerValues p = mapPower(b, port, sign, false);
    CHECK(p.valid && p.charging && p.amperageMa == 2500);

    // Alternate firmware: status=1 (charging) with positive raw current -> ChargePositive
    CurrentSignTracker sign2;
    sign2.configure(CurrentSignMode::Auto);
    sign2.observe(1, 2500000);
    CHECK(sign2.locked && sign2.chargePositive);
    PbmState b2 = makeQtiState(1, 6000, 4000000, 2500000, true, 9000000, 1500000, 6u);
    PowerValues p2 = mapPower(b2, port, sign2, false);
    CHECK(p2.valid && p2.charging && p2.amperageMa == 2500);
}

void testAdapterClassificationAndHvc()
{
    CurrentSignTracker sign;
    sign.configure(CurrentSignMode::DischargePositive);
    PortHint port;
    port.known = true;
    port.connected = true;
    port.sink = true;
    port.pd = true;
    port.powerMode = 3u;
    port.rdo = 2u << 28;
    port.pdos = 3u;
    port.pdo[0] = (100u << 10) | 300u;                    // 5V 3A
    port.pdo[1] = (180u << 10) | 300u;                    // 9V 3A
    port.pdo[2] = (0xcu << 28) | (110u << 17) | (33u << 8) | 80u; // PPS 3.3-11V 4A
    port.mv = 9000;
    port.ma = 3000;

    PbmState b = makeQtiState(1, 7500, 4100000, -4000000, true, 9000000, 2200000, 6u);
    PowerValues p = mapPower(b, port, sign, false);
    CHECK(p.valid && p.online && p.contractKnown);
    CHECK(p.adapterKind == AdapterKind::UsbPd);
    CHECK(std::strcmp(p.description, "PD") == 0);
    CHECK(p.watts == 27 && p.hvcCount == 3u && p.hvcIndex == 1u);
    CHECK(p.systemVoltageInMv == 9000 && p.systemCurrentInMa == 2200 && p.systemPowerInMw == 19800);
    CHECK(p.batteryPowerMw == 16400 && p.systemLoadMw == 3400);

    // QuickCharge via USB_ADAP_TYPE 0x81 without PD
    PortHint noPd;
    PbmState bQc = makeQtiState(1, 7500, 4100000, -3000000, true, 9000000, 1800000, 0x81u);
    PowerValues pQc = mapPower(bQc, noPd, sign, false);
    CHECK(pQc.adapterKind == AdapterKind::QuickCharge && std::strcmp(pQc.description, "QC") == 0);
}

void testReserveWeakAdapterAndCritical()
{
    Reserve r;
    PowerValues p = {};
    p.valid = true;
    p.percent = 10;
    p.online = true;
    p.charging = false;
    p.amperageMa = -500;
    p.toEmpty = 45;
    p.toFull = kTimeUnknown;

    // Below 30 s drain settle: still reported as external power
    ReserveView v = reserve(r, p, 1000ULL);
    CHECK(v.external && !v.warn && !v.critical);
    v = reserve(r, p, 30999ULL);
    CHECK(v.external && !v.warn);

    // At 30 s drain settle: drops external and warns
    v = reserve(r, p, 31000ULL);
    CHECK(!v.external && v.warn && !v.critical && v.remaining == 45u);

    // Critical at <= 2% on battery (immediate)
    r.reset();
    p.online = false;
    p.percent = 2;
    v = reserve(r, p, 40000ULL);
    CHECK(!v.external && v.warn && v.critical);
}

void testStage1WeakHostPortReplay()
{
    // Stage 1 live wire values: uon=1, st=1 (Charging), ibat=+1111000 (DischargePositive),
    // vbus=5079 mV, icl=1200 mA, uadap=6 (USB PD), 43%, 3834 mV, 30.4 C, 70 cycles.
    CurrentSignTracker sign;
    sign.configure(CurrentSignMode::Auto);
    sign.observe(2, 330000);  // Stage 1 cycle 2: st=2, ibat=+330000 -> DischargePositive locked
    CHECK(sign.locked && !sign.chargePositive);

    PortHint port;
    PbmState b = makeQtiState(1, 4300, 3834000, 1111000, true, 5079000, 541000, 6u);
    b.value[PbmChargeCounter] = 3381000;
    b.value[PbmFull] = 8221000;
    b.value[PbmTemperature] = 3040;
    b.value[PbmCycles] = 70;
    b.value[PbmUsbCurrentMax] = 1200000;
    b.value[PbmUsbInputLimit] = 1200000;

    PowerValues p = mapPower(b, port, sign, false);
    CHECK(p.valid && p.online && !p.charging && p.amperageMa == -1111);
    CHECK(p.percent == 43 && p.voltageMv == 3834 && p.cycles == 70);

    // Reserve should treat net drain at <= 10% as draining and warn after 30 s settle.
    Reserve r;
    p.percent = 10;
    ReserveView rv = reserve(r, p, 1000ULL);
    CHECK(rv.external && !rv.warn);
    rv = reserve(r, p, 31000ULL);
    CHECK(!rv.external && rv.warn);
}

}  // namespace

int main()
{
    testMuyuBoundsAndTelemetry();
    testCurrentSignAutoDetect();
    testAdapterClassificationAndHvc();
    testReserveWeakAdapterAndCritical();
    testStage1WeakHostPortReplay();
    if (failures) {
        std::printf("power_values_host: %d FAILURE(S)\n", failures);
        return 1;
    }
    std::printf("power_values_host: all passed\n");
    return 0;
}
