// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8635 (muyu) WCD9395 TX capture routing: RPMh VRM supplies, LPI GPIO 12 reset,
// LPI SoundWire mux, VA/TX/RX macro clocks, SoundWire v2 enumeration, and TX decimators.
#include <IOKit/IOService.h>
#include "CaptureHardware.h"
#include "SoundWire.h"
// GPL-2.0 capture/Wcd9395.cpp decoupled from MuyuAudioBackend build (待对照 muyu 实时 FDT/厂商模块核实).
#include "MuyuMicBoard.h"
#include "../../input/SpmiObserver.h"

extern "C" int muyu_adsp_vrm_enable(const char *resource, uint32_t millivolts);
extern "C" int muyu_adsp_vrm_disable(const char *resource);

namespace muyucapture {
namespace {

static_assert(sizeof(muyu::micboard::supply_names) / sizeof(*muyu::micboard::supply_names) ==
                  sizeof(muyu::micboard::supply_mv) / sizeof(*muyu::micboard::supply_mv),
              "supply_names and supply_mv lengths mismatch");
static_assert(muyu::micboard::decimator_gain_db <= 255u, "decimator_gain_db out of 8-bit range");
constexpr bool validBoardPinsAndDecs()
{
    if (muyu::micboard::lpi_reset_pin >= 0x20u || muyu::micboard::tx_clock_pin >= 0x20u ||
        muyu::micboard::rx_clock_pin >= 0x20u)
        return false;
    for (unsigned p : muyu::micboard::tx_data_pins) {
        if (p >= 0x20u) return false;
    }
    for (unsigned p : muyu::micboard::rx_data_pins) {
        if (p >= 0x20u) return false;
    }
    for (auto p : muyu::micboard::paths) {
        if (p.dec >= 8u) return false;
    }
    return true;
}
static_assert(validBoardPinsAndDecs(), "Capture LPI pin or decimator index out of range");

SoundWire txBus, rxBus;
Mmio lpi, txMacro, rxMacro, vaMacro;
bool railsOn = false, resetReleased = false, codecPrepared = false, clocksOn = false;
bool controlsTouched = false, portTouched = false, decimatorsOn = false, online = false;
unsigned starts = 0, stops = 0;
volatile uint32_t gAdcGain = muyu::micboard::adc_gain;
volatile uint32_t gDecGain = muyu::micboard::decimator_gain_db;

struct Gate {
    Mmio *region;
    unsigned offset, mask;
    unsigned before = 0;
};

Gate kGates[] = {
    {&vaMacro, 0x000, 1u},    {&vaMacro, 0x004, 3u},   {&vaMacro, 0x080, 2u},   {&vaMacro, 0x0d0, 0xeeu},
    {&vaMacro, 0x0d4, 0xeeu}, {&vaMacro, 0x0d8, 0xeeu}, {&vaMacro, 0x008, 3u},  {&txMacro, 0x000, 1u},
    {&txMacro, 0x004, 1u},    {&rxMacro, 0x100, 3u},   {&rxMacro, 0x104, 3u},   {&rxMacro, 0x108, 3u},
};

struct SavedPin {
    unsigned pin;
    uint32_t before;
    bool valid;
};

constexpr unsigned kPinMask = (3u << 11) | 0x3ffu;
constexpr unsigned kPinCount = 2u + sizeof(muyu::micboard::tx_data_pins) / sizeof(unsigned) +
                               sizeof(muyu::micboard::rx_data_pins) / sizeof(unsigned);
SavedPin gSavedPins[kPinCount] = {};

void bits(Mmio &m, unsigned at, unsigned mask, unsigned value)
{
    m.write(at, (m.read(at) & ~mask) | (value & mask));
}

bool openRegion(Mmio &r, unsigned addr, unsigned bytes)
{
    return r.base != 0 || r.open(addr, bytes);
}

bool mapRegisters()
{
    return openRegion(lpi, muyu::micboard::lpi, 0x20000u) && openRegion(vaMacro, muyu::micboard::va_macro, 0x2000u) &&
           openRegion(txMacro, muyu::micboard::tx_macro, 0x1000u) && openRegion(rxMacro, muyu::micboard::rx_macro, 0x1000u) &&
           openRegion(txBus.master, muyu::micboard::tx_master, 0x10000u) &&
           openRegion(rxBus.master, muyu::micboard::rx_master, 0x10000u);
}

bool configurePin(unsigned &slot, unsigned n, bool data, unsigned driveBits)
{
    if (slot >= kPinCount) return false;
    const unsigned off = n * 0x1000u;
    if (!gSavedPins[slot].valid) {
        gSavedPins[slot] = {n, lpi.read(off), true};
    }
    ++slot;
    const unsigned value = (1u << 11) | driveBits | (1u << 2) | (data ? 2u : 0u);
    bits(lpi, off, kPinMask, value);
    return (lpi.read(off) & kPinMask) == value;
}

bool enablePins()
{
    unsigned slot = 0;
    constexpr unsigned txDrive = 1u << 6; // 4 mA per live-fdt.dts tx_swr_*_active
    constexpr unsigned rxDrive = 0u << 6; // 2 mA per live-fdt.dts rx_swr_*_active
    if (!configurePin(slot, muyu::micboard::tx_clock_pin, false, txDrive) ||
        !configurePin(slot, muyu::micboard::rx_clock_pin, false, rxDrive))
        return false;
    for (unsigned n : muyu::micboard::tx_data_pins) {
        if (!configurePin(slot, n, true, txDrive)) return false;
    }
    for (unsigned n : muyu::micboard::rx_data_pins) {
        if (!configurePin(slot, n, true, rxDrive)) return false;
    }
    return true;
}

void restorePins()
{
    for (unsigned i = kPinCount; i > 0; --i) {
        SavedPin &s = gSavedPins[i - 1u];
        if (!s.valid) continue;
        bits(lpi, s.pin * 0x1000u, kPinMask, s.before);
        s.valid = false;
    }
}

void startBusClock(Mmio &m, unsigned reg)
{
    bits(m, reg, 2u, 2u);
    bits(m, reg, 1u, 1u);
    bits(m, reg, 2u, 0u);
}

void enableClocks()
{
    for (auto &g : kGates) g.before = g.region->read(g.offset) & g.mask;
    clocksOn = true;
    bits(vaMacro, 0x000u, 1u, 1u);
    bits(vaMacro, 0x004u, 3u, 3u);
    bits(vaMacro, 0x004u, 3u, 1u);
    bits(vaMacro, 0x080u, 2u, 2u);
    for (unsigned reg = 0x0d0u; reg <= 0x0d8u; reg += 4u) bits(vaMacro, reg, 0xeeu, 0xccu);
    startBusClock(vaMacro, 0x008u);
    bits(txMacro, 0x000u, 1u, 1u);
    bits(txMacro, 0x004u, 1u, 1u);
    bits(rxMacro, 0x100u, 3u, 3u);
    bits(rxMacro, 0x104u, 3u, 1u);
    startBusClock(rxMacro, 0x108u);
}

void restoreClocks()
{
    for (unsigned i = sizeof(kGates) / sizeof(kGates[0]); i > 0; --i) {
        const auto &g = kGates[i - 1u];
        bits(*g.region, g.offset, g.mask, g.before);
    }
    clocksOn = false;
}

void hpf(unsigned reg, unsigned value)
{
    bits(txMacro, reg + 4u, 0x60u, value << 5);
    bits(txMacro, reg + 0x18u, 3u, 2u);
    bits(txMacro, reg + 0x18u, 3u, 1u);
}

bool enableDecimators()
{
    decimatorsOn = true;
    const unsigned decGain = __atomic_load_n(&gDecGain, __ATOMIC_ACQUIRE);
    for (auto p : muyu::micboard::paths) {
        const unsigned reg = 0x400u + 0x80u * p.dec, mux = 0x100u + 8u * p.dec;
        bits(txMacro, mux, 15u, p.adc);
        bits(txMacro, mux + 4u, 3u, 1u);
        bits(txMacro, reg + 4u, 6u, 0u);  // ADC_DEFAULT
        bits(txMacro, reg, 0x3fu, 0x34u); // 48 kHz, muted, clock enabled
        hpf(reg, 2u);
    }
    IOSleep(6);
    for (auto p : muyu::micboard::paths) txMacro.write(0x40cu + 0x80u * p.dec, decGain);
    IOSleep(94);
    for (auto p : muyu::micboard::paths) bits(txMacro, 0x400u + 0x80u * p.dec, 16u, 0u);
    IOSleep(200);
    for (auto p : muyu::micboard::paths) {
        const unsigned reg = 0x400u + 0x80u * p.dec, mux = 0x100u + 8u * p.dec;
        hpf(reg, 1u);
        if ((txMacro.read(reg) & 0x3fu) != 0x24u || (txMacro.read(mux) & 15u) != p.adc ||
            (txMacro.read(mux + 4u) & 3u) != 1u || (txMacro.read(reg + 4u) & 0x60u) != 0x20u ||
            (txMacro.read(reg + 12u) & 255u) != decGain)
            return false;
    }
    return true;
}

void disableDecimators()
{
    for (auto p : muyu::micboard::paths) {
        const unsigned reg = 0x400u + 0x80u * p.dec, mux = 0x100u + 8u * p.dec;
        bits(txMacro, reg, 16u, 16u);
        bits(txMacro, reg, 32u, 0u);
        bits(txMacro, mux, 15u, 0u);
        bits(txMacro, mux + 4u, 3u, 0u);
        bits(txMacro, reg, 16u, 0u);
    }
    decimatorsOn = false;
}

void reportBus(IOService *s, SoundWire &bus, bool tx)
{
    if (!s) return;
    s->setProperty(tx ? "CaptureTxMasterVersion" : "CaptureRxMasterVersion", bus.version, 32);
    s->setProperty(tx ? "CaptureTxSlaveID" : "CaptureRxSlaveID", bus.identifier, 64);
    s->setProperty(tx ? "CaptureTxDeviceNumber" : "CaptureRxDeviceNumber", bus.slave, 32);
    s->setProperty(tx ? "CaptureTxLinkStatus" : "CaptureRxLinkStatus", bus.master.read(0x5064u), 32);
    s->setProperty(tx ? "CaptureTxSlaveStatus" : "CaptureRxSlaveStatus", bus.master.read(0x1090u), 32);
}

unsigned observeCodecSupplies(uint32_t *levels, unsigned count)
{
    if (!levels || !count) return 0;
    Mmio maps[3] = {};
    unsigned valid = 0;
    if (maps[0].open(pianoinput::kSpmiCore, pianoinput::kSpmiCoreBytes) &&
        maps[1].open(pianoinput::kSpmiCnfg, pianoinput::kSpmiCnfgBytes) &&
        maps[2].open(pianoinput::kSpmiObsv, pianoinput::kSpmiObsvBytes)) {
        pianoinput::Io io = {
            maps,
            [](void *p, pianoinput::Window w, uint32_t off) { return static_cast<Mmio *>(p)[unsigned(w)].read(off); },
            [](void *p, pianoinput::Window w, uint32_t off, uint32_t v) {
                static_cast<Mmio *>(p)[unsigned(w)].write(off, v);
            },
            [](void *, unsigned us) { IODelay(us); },
        };
        const auto arb = pianoinput::spmiArbiter(io);
        const unsigned n = sizeof(muyu::micboard::ldo_ppids) / sizeof(*muyu::micboard::ldo_ppids);
        for (unsigned i = 0; arb.v7 && i < n && i < count; ++i) {
            const auto apid = pianoinput::spmiFindApid(io, arb, muyu::micboard::ldo_ppids[i]).apid;
            uint8_t type = 0, mvLo = 0, mvHi = 0, enable = 0, status = 0;
            auto rd8 = [&](uint8_t reg, uint8_t &dst) {
                return pianoinput::spmiRead8(io, apid, reg, &dst) == pianoinput::ReadResult::ok;
            };
            if (!rd8(0x04u, type) || type == 0u || type == 0xffu || !rd8(0x40u, mvLo) || !rd8(0x41u, mvHi) ||
                !rd8(0x46u, enable) || !rd8(0x08u, status))
                continue;
            levels[i] = (uint32_t(status) << 24) | (uint32_t(enable) << 16) | (uint32_t(mvHi) << 8) | mvLo;
            valid |= 1u << i;
        }
    }
    for (auto &w : maps) w.close();
    return valid;
}

int fail(IOService *s, const char *phase, int error = -5)
{
    if (s) {
        s->setProperty("CaptureHardwarePhase", phase);
        s->setProperty("CaptureLastRegister", txBus.lastRegister, 32);
        s->setProperty("CaptureLastSoundWireIRQ", txBus.lastIrq, 32);
        s->setProperty("CaptureLastRegisterValue", txBus.lastResponse, 32);
    }
    return error;
}

} // namespace

int captureHardwareOn(void *owner)
{
    auto *s = static_cast<IOService *>(owner);
    if (online) return 0;
    if (clocksOn) return -16;
    if (!mapRegisters()) return fail(s, "register mapping failed");
    if (!railsOn) {
        unsigned votes = 0;
        int rc = 0;
        const unsigned count = sizeof(muyu::micboard::supply_names) / sizeof(*muyu::micboard::supply_names);
        for (unsigned i = 0; !rc && i < count; ++i) {
            rc = muyu_adsp_vrm_enable(muyu::micboard::supply_names[i], muyu::micboard::supply_mv[i]);
            if (!rc) votes |= 1u << i;
        }
        if (s) s->setProperty("CaptureSupplyVotes", votes, 32);
        if (rc) {
            for (unsigned j = count; j > 0; --j) {
                if (votes & (1u << (j - 1u))) (void)muyu_adsp_vrm_disable(muyu::micboard::supply_names[j - 1u]);
            }
            return fail(s, "codec supply vote failed", rc);
        }
        uint32_t observed[2] = {};
        const unsigned valid = observeCodecSupplies(observed, 2u);
        if (s) {
            s->setProperty("CaptureSupplyReadMask", valid, 32);
            s->setProperty("CaptureSupplyBobb1", observed[0], 32);
            s->setProperty("CaptureSupplyLdob7", observed[1], 32);
        }
        railsOn = true;
    }
    if (!resetReleased) {
        const unsigned resetOff = muyu::micboard::lpi_reset_pin * 0x1000u;
        bits(lpi, resetOff + 4u, 2u, 0u);
        bits(lpi, resetOff, kPinMask, (1u << 9) | (7u << 6)); // LPI GPIO output, 16 mA, bias-disable
        IOSleep(1);
        bits(lpi, resetOff + 4u, 2u, 2u);
        IOSleep(2);
        resetReleased = true;
    }
    if (!enablePins()) {
        restorePins();
        return fail(s, "SoundWire pin configuration failed");
    }
    enableClocks();
    const bool txAttached = txBus.start(muyu::micboard::tx_uid);
    reportBus(s, txBus, true);
    // RX enumeration may sleep for two seconds and cannot rescue absent TX.
    if (!txAttached) return fail(s, "TX slave enumeration failed");
    const bool rxAttached = rxBus.start(muyu::micboard::rx_uid);
    reportBus(s, rxBus, false);
    uint8_t chip = 0, status = 0, efuse = 0;
    if (!txBus.read(0x3402u, chip) || !txBus.read(0x30efu, status) || !txBus.read(0x34b0u, efuse))
        return fail(s, "WCD chip identification failed");
    if (s) {
        s->setProperty("CaptureWcdChipID1", chip, 32);
        s->setProperty("CaptureWcdEarStatus", status, 32);
        s->setProperty("CaptureWcdVariant", (efuse >> 1) & 15u, 32);
        s->setProperty("CaptureRxAttached", rxAttached ? kOSBooleanTrue : kOSBooleanFalse);
    }
    uint8_t analogBias = 0;
    if (!txBus.read(0x3001u, analogBias)) return fail(s, "WCD analog bias read failed");
    if (!codecPrepared || !(analogBias & 0x80u)) {
        return fail(s, "WCD analog bias init decoupled (待对照 muyu 实时 FDT/厂商模块核实)");
    }
    controlsTouched = true;
    const unsigned adcGain = __atomic_load_n(&gAdcGain, __ATOMIC_ACQUIRE);
    const unsigned decGain = __atomic_load_n(&gDecGain, __ATOMIC_ACQUIRE);
    (void)adcGain;
    (void)decGain;
    return fail(s, "WCD analog route decoupled (待对照 muyu 实时 FDT/厂商模块核实)");
    portTouched = true;
    if (!txBus.stream(true)) return fail(s, "SoundWire capture port failed");
    if (!enableDecimators()) return fail(s, "LPASS decimator readback failed");
    online = true;
    ++starts;
    if (s) {
        s->setProperty("CaptureHardwareStarts", starts, 32);
        s->setProperty("CaptureAdcGain", adcGain, 32);
        s->setProperty("CaptureDecimatorGainDb", decGain, 32);
        s->setProperty("CaptureHardwarePhase", "ADC1/ADC4 and DEC0/DEC1 active");
    }
    return 0;
}

void setCaptureHardwareGain(int adcGain, int decGain)
{
    if (adcGain >= 0) {
        const uint32_t clamped = adcGain > 31 ? 31u : uint32_t(adcGain);
        __atomic_store_n(&gAdcGain, clamped, __ATOMIC_RELEASE);
    }
    if (decGain >= 0) {
        const uint32_t clamped = decGain > 84 ? 84u : uint32_t(decGain);
        __atomic_store_n(&gDecGain, clamped, __ATOMIC_RELEASE);
    }
}

int captureHardwareOff(void *owner)
{
    auto *s = static_cast<IOService *>(owner);
    if (!clocksOn && !resetReleased && !railsOn) return 0;
    const char *warn = nullptr;
    if (clocksOn) {
        if (decimatorsOn) disableDecimators();
        if (portTouched) {
            portTouched = false;
            if (!txBus.stream(false)) warn = "SoundWire port disable failed";
        }
        if (controlsTouched) {
            controlsTouched = false;
            warn = "WCD analog disable decoupled (待对照 muyu 实时 FDT/厂商模块核实)";
        }
        if ((txBus.version >> 24) == 2u) txBus.master.write(0x5004u, 0u);
        if ((rxBus.version >> 24) == 2u) rxBus.master.write(0x5004u, 0u);
        restoreClocks();
        restorePins();
    }
    if (resetReleased) {
        const unsigned resetOff = muyu::micboard::lpi_reset_pin * 0x1000u;
        bits(lpi, resetOff + 4u, 2u, 0u);
        resetReleased = false;
        codecPrepared = false;
    }
    if (railsOn) {
        const unsigned count = sizeof(muyu::micboard::supply_names) / sizeof(*muyu::micboard::supply_names);
        unsigned disabled = 0;
        bool allDisabled = true;
        for (unsigned i = count; i > 0; --i) {
            const int rc = muyu_adsp_vrm_disable(muyu::micboard::supply_names[i - 1u]);
            if (!rc) disabled |= 1u << (i - 1u);
            else {
                allDisabled = false;
                if (!warn) warn = "codec supply disable failed";
            }
        }
        if (s) s->setProperty("CaptureSupplyDisabled", disabled, 32);
        if (allDisabled) railsOn = false;
    }
    if (online) {
        online = false;
        ++stops;
        if (s) {
            s->setProperty("CaptureHardwareStops", stops, 32);
            s->setProperty("CaptureHardwarePhase", "idle");
        }
    }
    if (warn) {
        (void)fail(s, warn, 0);
        if (s) s->setProperty("CaptureHardwareStopWarning", warn);
    }
    return 0;
}

} // namespace muyucapture
