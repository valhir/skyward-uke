// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "FatVolume.h"
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomSmem.h"
#include "MuyuAdspGlink.h"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

static int readMemory(void *ctx, uint64_t offset, void *to, size_t bytes)
{
    auto *mem = static_cast<std::vector<uint8_t> *>(ctx);
    if (offset > mem->size() || bytes > mem->size() - offset) return -1;
    std::memcpy(to, mem->data() + offset, bytes);
    return 0;
}
static void put16(uint8_t *p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, uint16_t(v)); put16(p + 2, uint16_t(v >> 16)); }

static void testFatLongNameSequenceZero()
{
    constexpr uint32_t sectors = 1 + 512 + 65525;
    std::vector<uint8_t> bytes(size_t(sectors) * 512);
    uint8_t *boot = bytes.data();
    put16(boot + 11, 512); boot[13] = 1; put16(boot + 14, 1); boot[16] = 1;
    put32(boot + 32, sectors); put32(boot + 36, 512); put32(boot + 44, 2);
    boot[510] = 0x55; boot[511] = 0xaa;
    uint8_t *root = bytes.data() + size_t(513) * 512;
    root[0] = 0; root[11] = 0x0f; // Malformed LFN sequence zero must be discarded.
    std::memcpy(root + 32, "NOTFOUNDTXT", 11); root[43] = 0x20;
    root[64] = 0;
    FatVolume volume{};
    assert(fat_mount(&volume, bytes.size(), readMemory, &bytes) == FatOk);
    FatFile file{};
    assert(fat_open(&volume, "missing-long-name.txt", &file) == FatNotFound);
}
static void testMdtOverflowInputs()
{
    QcomMdtImage image{};
    image.hash = 0; image.count = 1; image.header_size = UINT64_MAX - 3;
    image.segment[0].file_size = 8;
    assert(qcom_mdt_metadata_size(&image) == 0);
    assert(qcom_mdt_metadata(&image, readMemory, nullptr, nullptr, UINT64_MAX) == QcomMdtBadHeaders);
    image.min_address = 0; image.max_address = UINT64_MAX - 3;
    assert(qcom_mdt_span(&image) == 0);
}
static void testQmpShortBuffer()
{
    uint32_t ram[8]{};
    QcomQmp q{};
    qcom_qmp_init(&q, ram, 16, nullptr, nullptr);
    assert(qcom_qmp_step(&q) == QcomQmpBadDescriptor);
}
static void testSmemNonalignedPartition()
{
    alignas(4) uint32_t words[4096]{};
    auto *raw = reinterpret_cast<uint8_t *>(words);
    // Valid table signature/version and one matching partition with a misaligned size.
    put32(raw + 0x3000, 0x434f5424); put32(raw + 0x3004, 1); put32(raw + 0x3008, 1);
    put32(raw + 0x3020, 0x100);
    put32(raw + 0x3024, 0x101);
    put32(raw + 0x302c, (QCOM_SMEM_HOST_GLOBAL << 16) | QCOM_SMEM_HOST_APPS);
    QcomSmem smem{raw, sizeof words};
    QcomSmemPartition part{};
    assert(qcom_smem_partition(&smem, QCOM_SMEM_HOST_APPS, QCOM_SMEM_HOST_GLOBAL, &part) == QcomSmemBadPartition);
}
static void testVrmEnableDisableSymmetry()
{
    muyuadsp::VrmBatch on{}, off{};
    assert(!muyuadsp::vrmEncodeEnable(0u, 1800u, &on));
    assert(!muyuadsp::vrmEncodeEnable(0x40000u, 1800u, nullptr));
    assert(!muyuadsp::vrmEncodeDisable(0u, &off));
    assert(!muyuadsp::vrmEncodeDisable(0x40000u, nullptr));

    // LDO with voltage (e.g. ldob7 at 1800 mV): voltage + mode + enable.
    assert(muyuadsp::vrmEncodeEnable(0x40100u, 1800u, &on));
    assert(on.count == 3u);
    assert(on.addrs[0] == 0x40100u && on.vals[0] == 1800u);
    assert(on.addrs[1] == 0x40108u && on.vals[1] == 7u);
    assert(on.addrs[2] == 0x40104u && on.vals[2] == 1u);

    // Disable clears enable (+4) before mode (+8).
    assert(muyuadsp::vrmEncodeDisable(0x40100u, &off));
    assert(off.count == 2u);
    assert(off.addrs[0] == 0x40104u && off.vals[0] == 0u);
    assert(off.addrs[1] == 0x40108u && off.vals[1] == 0u);

    // BOB without voltage override (e.g. bobb1): mode + enable.
    assert(muyuadsp::vrmEncodeEnable(0x40200u, 0u, &on));
    assert(on.count == 2u);
    assert(on.addrs[0] == 0x40208u && on.vals[0] == 7u);
    assert(on.addrs[1] == 0x40204u && on.vals[1] == 1u);
    assert(muyuadsp::vrmEncodeDisable(0x40200u, &off));
    assert(off.count == 2u);
    assert(off.addrs[0] == 0x40204u && off.vals[0] == 0u);
    assert(off.addrs[1] == 0x40208u && off.vals[1] == 0u);
}
int main()
{
    testFatLongNameSequenceZero();
    testMdtOverflowInputs();
    testQmpShortBuffer();
    testSmemNonalignedPartition();
    testVrmEnableDisableSymmetry();
}
