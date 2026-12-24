// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "FatVolume.h"
#include "QcomFastrpcProto.h"
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomQrtr.h"
#include "QcomSmem.h"
#include "MuyuAdspGlink.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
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

    assert(muyuadsp::vrmEncodeEnable(0x40100u, 1800u, &on));
    assert(on.count == 3u);
    assert(on.addrs[0] == 0x40100u && on.vals[0] == 1800u);
    assert(on.addrs[1] == 0x40108u && on.vals[1] == 7u);
    assert(on.addrs[2] == 0x40104u && on.vals[2] == 1u);

    assert(muyuadsp::vrmEncodeDisable(0x40100u, &off));
    assert(off.count == 2u);
    assert(off.addrs[0] == 0x40104u && off.vals[0] == 0u);
    assert(off.addrs[1] == 0x40108u && off.vals[1] == 0u);

    assert(muyuadsp::vrmEncodeEnable(0x40200u, 0u, &on));
    assert(on.count == 2u);
    assert(on.addrs[0] == 0x40208u && on.vals[0] == 7u);
    assert(on.addrs[1] == 0x40204u && on.vals[1] == 1u);
    assert(muyuadsp::vrmEncodeDisable(0x40200u, &off));
    assert(off.count == 2u);
    assert(off.addrs[0] == 0x40204u && off.vals[0] == 0u);
    assert(off.addrs[1] == 0x40208u && off.vals[1] == 0u);
}

struct QrtrCapture {
    std::vector<std::vector<uint8_t>> tx;
    int refuseNext = 0;
    uint32_t lastSvcAdded = 0;
    uint32_t lastSvcNode = 0;
    uint32_t lastSvcPort = 0;
    int svcEvents = 0;
    int svcRemoved = 0;
    uint32_t lastPortRx = 0;
    std::vector<uint8_t> lastData;
    int dataHookHits = 0;
};

static int qrtrSendCap(void *ctx, const uint8_t *pkt, uint32_t len)
{
    auto *c = static_cast<QrtrCapture *>(ctx);
    if (c->refuseNext > 0) {
        c->refuseNext--;
        return -1;
    }
    c->tx.emplace_back(pkt, pkt + len);
    return 0;
}

static void qrtrSvcCap(void *ctx, QcomQrtr *, uint32_t svc, uint32_t, uint32_t node, uint32_t port, int added)
{
    auto *c = static_cast<QrtrCapture *>(ctx);
    c->svcEvents++;
    if (added) {
        c->lastSvcAdded = svc;
        c->lastSvcNode = node;
        c->lastSvcPort = port;
    } else {
        c->svcRemoved++;
    }
}

static void qrtrPortRxCap(void *ctx, QcomQrtr *, uint32_t port, uint32_t, uint32_t, const uint8_t *data, uint32_t len)
{
    auto *c = static_cast<QrtrCapture *>(ctx);
    c->lastPortRx = port;
    c->lastData.assign(data, data + len);
}

static void qrtrDataHookCap(void *ctx, QcomQrtr *, uint32_t port, uint32_t, uint32_t, const uint8_t *data, uint32_t len)
{
    auto *c = static_cast<QrtrCapture *>(ctx);
    c->dataHookHits++;
    c->lastPortRx = port;
    c->lastData.assign(data, data + len);
}

static std::vector<uint8_t> buildQrtrPkt(uint32_t ver, uint32_t type, uint32_t srcNode, uint32_t srcPort,
                                         uint32_t confirm, uint32_t dstNode, uint32_t dstPort,
                                         const std::vector<uint8_t> &payload)
{
    const uint32_t padded = (uint32_t(payload.size()) + 3u) & ~3u;
    std::vector<uint8_t> out(QCOM_QRTR_HEADER + padded, 0);
    put32(out.data() + 0, ver);
    put32(out.data() + 4, type);
    put32(out.data() + 8, srcNode);
    put32(out.data() + 12, srcPort);
    put32(out.data() + 16, confirm);
    put32(out.data() + 20, uint32_t(payload.size()));
    put32(out.data() + 24, dstNode);
    put32(out.data() + 28, dstPort);
    if (!payload.empty()) std::memcpy(out.data() + QCOM_QRTR_HEADER, payload.data(), payload.size());
    return out;
}

static void testQrtrFramingAndRouting()
{
    QrtrCapture cap;
    QcomQrtr q{};
    qcom_qrtr_init(&q, 1u, qrtrSendCap, &cap);
    qcom_qrtr_set_service_hook(&q, qrtrSvcCap, &cap);
    assert(qcom_qrtr_add_service(&q, QCOM_SERVLOC_SERVICE, QCOM_SERVLOC_INSTANCE, 1u, qrtrPortRxCap, &cap) == 0);
    assert(qcom_qrtr_add_service(&q, 0u, 0u, 0x4001u, qrtrPortRxCap, &cap) == 0);
    // Reject CTRL port registration.
    assert(qcom_qrtr_add_service(&q, 99u, 1u, QCOM_QRTR_PORT_CTRL, qrtrPortRxCap, &cap) == -1);

    // Start sends HELLO.
    qcom_qrtr_start(&q);
    assert(q.hello_sent == 1u && cap.tx.size() == 1u);
    assert(qcom_qrtr_le32(cap.tx[0].data() + 4) == QCOM_QRTR_HELLO);

    // Receive remote HELLO from node 2 -> announces servloc (port 1).
    std::vector<uint8_t> helloPay(QCOM_QRTR_CTRL_BYTES, 0);
    put32(helloPay.data(), QCOM_QRTR_HELLO);
    auto pkt = buildQrtrPkt(1u, QCOM_QRTR_HELLO, 2u, QCOM_QRTR_PORT_CTRL, 0u, QCOM_QRTR_NODE_BROADCAST, QCOM_QRTR_PORT_CTRL, helloPay);
    assert(qcom_qrtr_receive(&q, pkt.data(), uint32_t(pkt.size())) == 0);
    assert(q.hello_received == 1u && q.remote_node == 2u);
    assert(cap.tx.size() >= 2u);

    // NEW_SERVER announces SNS_CLIENT_SVC (400) on 2:0x1002.
    std::vector<uint8_t> ns(QCOM_QRTR_CTRL_BYTES, 0);
    put32(ns.data() + 0, QCOM_QRTR_NEW_SERVER);
    put32(ns.data() + 4, 400u);
    put32(ns.data() + 8, 0x101u);
    put32(ns.data() + 12, 2u);
    put32(ns.data() + 16, 0x1002u);
    pkt = buildQrtrPkt(1u, QCOM_QRTR_NEW_SERVER, 2u, QCOM_QRTR_PORT_CTRL, 0u, QCOM_QRTR_NODE_BROADCAST, QCOM_QRTR_PORT_CTRL, ns);
    assert(qcom_qrtr_receive(&q, pkt.data(), uint32_t(pkt.size())) == 0);
    assert(qcom_qrtr_find_remote(&q, 400u) == 0);
    assert(cap.lastSvcAdded == 400u && cap.lastSvcNode == 2u && cap.lastSvcPort == 0x1002u);

    char svcText[96]{};
    qcom_qrtr_format_services(&q, svcText, sizeof svcText);
    assert(std::strcmp(svcText, "190:101") == 0);

    // DATA routing to local port 0x4001 from node 7 with confirm_rx=1 -> sends RESUME_TX to src_node (7), not remote_node (2).
    std::vector<uint8_t> data = {0xde, 0xad, 0xbe, 0xef, 0x42};
    const size_t txBefore = cap.tx.size();
    pkt = buildQrtrPkt(1u, QCOM_QRTR_DATA, 7u, 0x1002u, 1u, 1u, 0x4001u, data);
    assert(qcom_qrtr_receive(&q, pkt.data(), uint32_t(pkt.size())) == 0);
    assert(cap.lastPortRx == 0x4001u && cap.lastData == data);
    assert(q.resumes_sent == 1u && cap.tx.size() == txBefore + 1u);
    assert(qcom_qrtr_le32(cap.tx.back().data() + 4) == QCOM_QRTR_RESUME_TX);
    assert(qcom_qrtr_le32(cap.tx.back().data() + 24) == 7u);

    // Port removal compacts local table and refuses CTRL port.
    assert(qcom_qrtr_remove_port(&q, QCOM_QRTR_PORT_CTRL) == -1);
    assert(qcom_qrtr_remove_port(&q, 0x4001u) == 0);
    assert(qcom_qrtr_remove_port(&q, 0x4001u) == -1);
    // Re-add port 0x4001 for subsequent tests.
    assert(qcom_qrtr_add_service(&q, 0u, 0u, 0x4001u, qrtrPortRxCap, &cap) == 0);

    // Unrouted port increments rx_unrouted before data_hook, invokes data_hook after.
    pkt = buildQrtrPkt(1u, QCOM_QRTR_DATA, 2u, 0x1002u, 0u, 1u, 0x5555u, data);
    assert(qcom_qrtr_receive(&q, pkt.data(), uint32_t(pkt.size())) == 0);
    assert(q.rx_unrouted == 1u);
    qcom_qrtr_set_data_hook(&q, qrtrDataHookCap, &cap);
    assert(qcom_qrtr_receive(&q, pkt.data(), uint32_t(pkt.size())) == 0);
    assert(cap.dataHookHits == 1);

    // TX refusal counter.
    cap.refuseNext = 1;
    assert(qcom_qrtr_send_data(&q, 0x4001u, 2u, 0x1002u, data.data(), uint32_t(data.size())) == -1);
    assert(q.tx_refused == 1u);

    // Oversized TX rejected cleanly.
    std::vector<uint8_t> huge(QCOM_QRTR_MAX_PACKET, 0x11);
    assert(qcom_qrtr_send_data(&q, 0x4001u, 2u, 0x1002u, huge.data(), uint32_t(huge.size())) == -1);

    // Malformed packets rejected and counted.
    const uint32_t badBefore = q.rx_bad;
    assert(qcom_qrtr_receive(&q, nullptr, 0u) == -1);
    assert(qcom_qrtr_receive(&q, pkt.data(), 12u) == -1);
    auto badVer = buildQrtrPkt(2u, QCOM_QRTR_DATA, 2u, 1u, 0u, 1u, 1u, {});
    assert(qcom_qrtr_receive(&q, badVer.data(), uint32_t(badVer.size())) == -1);
    auto badSize = buildQrtrPkt(1u, QCOM_QRTR_DATA, 2u, 1u, 0u, 1u, 1u, data);
    put32(badSize.data() + 20, 9999u);
    assert(qcom_qrtr_receive(&q, badSize.data(), uint32_t(badSize.size())) == -1);
    auto shortCtrl = buildQrtrPkt(1u, QCOM_QRTR_NEW_SERVER, 2u, QCOM_QRTR_PORT_CTRL, 0u, 1u, QCOM_QRTR_PORT_CTRL, {4, 0, 0, 0});
    assert(qcom_qrtr_receive(&q, shortCtrl.data(), uint32_t(shortCtrl.size())) == -1);
    assert(q.rx_bad == badBefore + 5u);

    // BYE clears remote servers and invokes remove hook.
    std::vector<uint8_t> byePay(QCOM_QRTR_CTRL_BYTES, 0);
    put32(byePay.data(), QCOM_QRTR_BYE);
    pkt = buildQrtrPkt(1u, QCOM_QRTR_BYE, 2u, QCOM_QRTR_PORT_CTRL, 0u, QCOM_QRTR_NODE_BROADCAST, QCOM_QRTR_PORT_CTRL, byePay);
    assert(qcom_qrtr_receive(&q, pkt.data(), uint32_t(pkt.size())) == 0);
    assert(q.remote_count == 0u && q.hello_received == 0u && cap.svcRemoved == 1);
}

static std::vector<uint8_t> makeServlocReq(uint16_t txn, const char *svcName, bool includeOffset = false, uint32_t offset = 0)
{
    const uint16_t nameLen = uint16_t(std::strlen(svcName) + 1u);
    uint16_t tlvLen = uint16_t(3u + nameLen + (includeOffset ? 7u : 0u));
    std::vector<uint8_t> req(QCOM_QMI_HEADER + tlvLen, 0);
    req[0] = QCOM_QMI_REQUEST;
    put16(req.data() + 1, txn);
    put16(req.data() + 3, QCOM_SERVLOC_GET_DOMAIN_LIST);
    put16(req.data() + 5, tlvLen);
    req[7] = 0x01u;
    put16(req.data() + 8, nameLen);
    std::memcpy(req.data() + 10, svcName, nameLen);
    if (includeOffset) {
        size_t at = 10u + nameLen;
        req[at] = 0x10u;
        put16(req.data() + at + 1, 4u);
        put32(req.data() + at + 3, offset);
    }
    return req;
}

static void testQmiServloc()
{
    static const char *const kSensors[] = {"sns/sensors", "qsh/sensors", "sensors/registry", nullptr};
    static const char *const kAudio[] = {"avs/audio", nullptr};
    static const QcomPdDomain kDomains[] = {
        {"msm/adsp/audio_pd", 74u, kAudio},
        {"msm/adsp/sensor_pd", 74u, kSensors},
        {"msm/adsp/root_pd", 74u, nullptr},
    };
    uint8_t out[256]{};

    // Sensor PD lookup for "sns/sensors" returns exactly 1 domain.
    auto req = makeServlocReq(0x1234u, "sns/sensors");
    uint32_t n = qcom_servloc_answer(kDomains, 3u, req.data(), uint32_t(req.size()), out, sizeof out);
    assert(n > QCOM_QMI_HEADER);
    QcomQmiMessage resp{};
    assert(qcom_qmi_parse(out, n, &resp) == 0);
    assert(resp.type == QCOM_QMI_RESPONSE && resp.transaction == 0x1234u && resp.message == QCOM_SERVLOC_GET_DOMAIN_LIST);
    uint32_t sz = 0;
    const uint8_t *total = qcom_qmi_tlv(&resp, 0x10u, &sz);
    assert(total && sz == 2u && qcom_qrtr_le16(total) == 1u);
    const uint8_t *list = qcom_qmi_tlv(&resp, 0x12u, &sz);
    assert(list && sz > 1u && list[0] == 1u);
    const uint8_t dlen = list[1];
    assert(dlen == std::strlen("msm/adsp/sensor_pd"));
    assert(std::memcmp(list + 2, "msm/adsp/sensor_pd", dlen) == 0);
    assert(qcom_qrtr_le32(list + 2 + dlen) == 74u);

    // Every domain provides "tms/servreg"; pagination offset=1 lists 2 domains.
    req = makeServlocReq(7u, "tms/servreg", true, 1u);
    n = qcom_servloc_answer(kDomains, 3u, req.data(), uint32_t(req.size()), out, sizeof out);
    assert(n > QCOM_QMI_HEADER && qcom_qmi_parse(out, n, &resp) == 0);
    total = qcom_qmi_tlv(&resp, 0x10u, &sz);
    assert(total && sz == 2u && qcom_qrtr_le16(total) == 3u);
    list = qcom_qmi_tlv(&resp, 0x12u, &sz);
    assert(list && list[0] == 2u);

    // Small buffer & wrong msg type rejected.
    assert(qcom_servloc_answer(kDomains, 3u, req.data(), uint32_t(req.size()), out, 8u) == 0u);
    req[0] = QCOM_QMI_RESPONSE;
    assert(qcom_servloc_answer(kDomains, 3u, req.data(), uint32_t(req.size()), out, sizeof out) == 0u);

    // Truncated QMI TLV rejected.
    uint8_t badQmi[10] = {0, 1, 0, 0x21, 0, 3, 0, 1, 0xff, 0};
    assert(qcom_qmi_parse(badQmi, sizeof badQmi, &resp) == 0);
    assert(qcom_qmi_tlv(&resp, 1u, &sz) == nullptr);
}

static void testFastrpcCb12()
{
    // Verified SM8635 cliffs compute_cb12 constants.
    assert(MUYU_FASTRPC_COMPUTE_CB == 12u);
    assert(MUYU_FASTRPC_PD_SENSORS == 2u);
    assert(qcom_fastrpc_validate_sid(0x1005u, 0x80u) == 1);
    assert(qcom_fastrpc_validate_sid(0x1045u, 0x20u) == 1);
    assert(qcom_fastrpc_validate_sid(0x1003u, 0x80u) == 0);
    assert(qcom_fastrpc_validate_sid(0x1005u, 0x20u) == 0);

    // DMA range validation (4K aligned, <4 GiB, inside IOVA pool 0x10000000..0x100000000).
    assert(qcom_fastrpc_validate_dma_range(0x9d400000ull, QCOM_FASTRPC_PAGE_SIZE) == 1);
    assert(qcom_fastrpc_validate_dma_range(0u, QCOM_FASTRPC_PAGE_SIZE) == 0);
    assert(qcom_fastrpc_validate_dma_range(0x0ff00000ull, QCOM_FASTRPC_PAGE_SIZE) == 0); // below IOVA base
    assert(qcom_fastrpc_validate_dma_range(0x9d400001ull, QCOM_FASTRPC_PAGE_SIZE) == 0); // unaligned
    assert(qcom_fastrpc_validate_dma_range(0xfffff000ull, 0x2000ull) == 0);              // crosses 4 GiB

    // Bounds checks on metadata size & align_up overflow.
    assert(qcom_fastrpc_meta_size(QCOM_FASTRPC_MAX_SCALARS + 1u) == 0u);
    assert(qcom_fastrpc_align_up(UINT32_MAX, 128u) == 0u);
    assert(qcom_fastrpc_align_up(1u, 3u) == 0u);

    alignas(16) uint8_t page[QCOM_FASTRPC_PAGE_SIZE]{};
    QcomFastrpcMsg msg{};
    const uint64_t pa = 0xd0020000ull;
    assert(qcom_fastrpc_build_attach_sns(page, pa, 4u, 103, &msg) == 0);
    assert(msg.handle == QCOM_FASTRPC_INIT_HANDLE);
    assert((msg.ctx & 0x3u) == MUYU_FASTRPC_PD_SENSORS);
    assert(msg.addr == ((MUYU_FASTRPC_SID_INDEX << 32) | pa));
    assert(msg.size == QCOM_FASTRPC_PAGE_SIZE);

    uint32_t out0Off = 0;
    assert(qcom_fastrpc_build_remotectl_open(page, pa, 7u, 103, MUYU_FASTRPC_PD_SENSORS,
                                             "adsp_default_listener", &out0Off, &msg) == 0);
    assert(out0Off > 0u && out0Off + 8u <= QCOM_FASTRPC_PAGE_SIZE);
    std::string tooLong(130, 'a');
    assert(qcom_fastrpc_build_remotectl_open(page, pa, 7u, 103, MUYU_FASTRPC_PD_SENSORS,
                                             tooLong.c_str(), &out0Off, &msg) == -1);
    assert(qcom_fastrpc_build_invoke0(page, pa, 8u, 103, MUYU_FASTRPC_PD_SENSORS, 9u, 0u, &msg) == 0);
    assert(msg.handle == 9u);

    // Response parsing & short buffer rejection.
    uint8_t rsp[12]{};
    put32(rsp + 0, 0x00040002u);
    put32(rsp + 4, 0u);
    put32(rsp + 8, 0u);
    uint64_t rctx = 0;
    int32_t rv = -1;
    assert(qcom_fastrpc_parse_rsp(rsp, sizeof rsp, &rctx, &rv) == 0);
    assert(rctx == 0x00040002ull && rv == 0);
    assert(qcom_fastrpc_parse_rsp(rsp, 4u, &rctx, &rv) == -1);

    // s2idle pause/resume transmit guard.
    QcomFastrpcState st{};
    qcom_fastrpc_state_init(&st);
    assert(st.cb == 12u && st.pd_type == 2u && st.sid_a == 0x1005u && st.sid_b == 0x1045u);
    assert(qcom_fastrpc_can_transmit(&st) == 0);
    st.ch_up = 1u;
    assert(qcom_fastrpc_can_transmit(&st) == 1);
    st.paused = 1u;
    assert(qcom_fastrpc_can_transmit(&st) == 0); // s2idle quiesce blocks TX
    st.paused = 0u;
    assert(qcom_fastrpc_can_transmit(&st) == 1);
    st.stage = QcomFastrpcFault;
    assert(qcom_fastrpc_can_transmit(&st) == 0);
}

static void testSensorsDefaultOffContract()
{
    muyuadsp::MuyuAdspSensorsStatus st{};
    assert(st.enabled == 0);
    assert(st.paused == 0);
    assert(st.qrtrStage == 0);
    assert(st.servlocAnswered == 0u);
    assert(st.fastrpcSidA == 0x1005u);
    assert(st.fastrpcSidB == 0x1045u);
    assert(st.fastrpcPdType == 2u);
}

int main()
{
    testFatLongNameSequenceZero();
    testMdtOverflowInputs();
    testQmpShortBuffer();
    testSmemNonalignedPartition();
    testVrmEnableDisableSymmetry();
    testQrtrFramingAndRouting();
    testQmiServloc();
    testFastrpcCb12();
    testSensorsDefaultOffContract();
    std::printf("PASS: MuyuAdspCore host tests (ASan+UBSan, all checks passed)\n");
    return 0;
}
