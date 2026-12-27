/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C11 core logic for MuyuControl (Xiaomi Pad 7 Pro / muyu, SM8635).
 * Parses live sysctl lines (machdep.muyu_thermal, machdep.piano_cpuidle[_raw],
 * machdep.piano_wifi_irq_stats), merges AppleSmartBattery properties, formats
 * menu-bar/report strings, and builds safe Stage 0 mailbox + CLI action plans.
 */
#include "MuyuControlCore.h"

#include "../../boot/stage0/handoff.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool parse_i64_strict(const char *s, int64_t *out)
{
    char *end = NULL;
    long long v;

    if (!s || !*s || !out) {
        return false;
    }
    errno = 0;
    v = strtoll(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = (int64_t)v;
    return true;
}

static bool parse_u64_strict(const char *s, uint64_t *out)
{
    char *end = NULL;
    unsigned long long v;

    if (!s || !*s || *s == '-' || !out) {
        return false;
    }
    errno = 0;
    v = strtoull(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = (uint64_t)v;
    return true;
}

static bool parse_double_strict(const char *s, double *out)
{
    char *end = NULL;
    double v;

    if (!s || !*s || !out) {
        return false;
    }
    errno = 0;
    v = strtod(s, &end);
    if (errno != 0 || end == s || *end != '\0' || !isfinite(v)) {
        return false;
    }
    *out = v;
    return true;
}

/* Extract value for a whitespace-delimited key=value token without mutating input. */
static bool kv_find(const char *text, const char *key, char *val_out, size_t val_cap)
{
    const size_t klen = strlen(key);
    const char *p = text;

    if (!text || !key || !val_out || val_cap == 0u) {
        return false;
    }
    while (*p) {
        while (*p && isspace((unsigned char)*p)) {
            ++p;
        }
        if (!*p) {
            break;
        }
        const char *tok_start = p;
        while (*p && !isspace((unsigned char)*p)) {
            ++p;
        }
        const size_t tok_len = (size_t)(p - tok_start);
        if (tok_len > klen + 1u &&
            strncmp(tok_start, key, klen) == 0 &&
            tok_start[klen] == '=') {
            const size_t vlen = tok_len - (klen + 1u);
            if (vlen >= val_cap) {
                return false;
            }
            memcpy(val_out, tok_start + klen + 1u, vlen);
            val_out[vlen] = '\0';
            return true;
        }
    }
    return false;
}

MuyuProfile muyu_normalize_profile(const char *raw)
{
    if (!raw || !*raw) {
        return MUYU_PROFILE_UNKNOWN;
    }
    if (strcasecmp(raw, "performance") == 0 || strcmp(raw, "\xe6\x80\xa7\xe8\x83\xbd") == 0) {
        return MUYU_PROFILE_PERFORMANCE;
    }
    if (strcasecmp(raw, "balanced") == 0 || strcmp(raw, "\xe5\xb9\xb3\xe8\xa1\xa1") == 0) {
        return MUYU_PROFILE_BALANCED;
    }
    if (strcasecmp(raw, "battery") == 0 || strcmp(raw, "\xe7\xbb\xad\xe8\x88\xaa") == 0) {
        return MUYU_PROFILE_BATTERY;
    }
    return MUYU_PROFILE_UNKNOWN;
}

const char *muyu_profile_name(MuyuProfile profile)
{
    switch (profile) {
    case MUYU_PROFILE_PERFORMANCE:
        return "Performance";
    case MUYU_PROFILE_BALANCED:
        return "Balanced";
    case MUYU_PROFILE_BATTERY:
        return "Battery";
    default:
        return "Unknown";
    }
}

static bool parse_u32_triplet(const char *s, uint32_t out[MUYU_CONTROL_NUM_CLUSTERS])
{
    const char *p = s;
    if (!s || !out) {
        return false;
    }
    for (size_t i = 0u; i < MUYU_CONTROL_NUM_CLUSTERS; ++i) {
        const char *slash = strchr(p, '/');
        char part[24];
        size_t len;
        uint64_t v = 0;

        if (i + 1u < MUYU_CONTROL_NUM_CLUSTERS) {
            if (!slash) {
                return false;
            }
            len = (size_t)(slash - p);
        } else {
            if (slash) {
                return false;
            }
            len = strlen(p);
        }
        if (len == 0u || len >= sizeof(part)) {
            return false;
        }
        memcpy(part, p, len);
        part[len] = '\0';
        if (!parse_u64_strict(part, &v) || v > UINT32_MAX) {
            return false;
        }
        out[i] = (uint32_t)v;
        if (slash) {
            p = slash + 1;
        }
    }
    return true;
}

static bool parse_temp_deci_c(const char *text, const char *key, int32_t *out)
{
    char val[64];
    int64_t n = 0;
    if (!kv_find(text, key, val, sizeof(val)) || !parse_i64_strict(val, &n)) {
        return false;
    }
    /* Reject sentinel values (e.g. -2049 deciC or uninitialized extremes). */
    if (n < -400 || n > 1500) {
        return false;
    }
    *out = (int32_t)n;
    return true;
}

/* SM8635 Adreno 735 OPP ceiling presets (boards/muyu/board.toml); live OPP clamping
 * semantics 待对照 muyu 实时 FDT/厂商模块核实. */
static const uint32_t kGpuCapPresets[MUYU_GPU_CAP_PRESET_COUNT] = {
    0u, 1000u, 900u, 835u, 684u, 500u, 353u,
};

const uint32_t *muyu_gpu_cap_presets(size_t *count_out)
{
    if (count_out) {
        *count_out = MUYU_GPU_CAP_PRESET_COUNT;
    }
    return kGpuCapPresets;
}

bool muyu_is_valid_gpu_cap_mhz(uint32_t mhz)
{
    for (size_t i = 0u; i < MUYU_GPU_CAP_PRESET_COUNT; ++i) {
        if (kGpuCapPresets[i] == mhz) {
            return true;
        }
    }
    return false;
}

int32_t muyu_brightness_pct(int32_t code, int32_t min_code, int32_t max_code)
{
    if (max_code <= min_code) {
        return -1;
    }
    if (code <= min_code) {
        return 0;
    }
    if (code >= max_code) {
        return 100;
    }
    const int64_t num = (int64_t)(code - min_code) * 100;
    const int64_t den = (int64_t)(max_code - min_code);
    return (int32_t)((num + den / 2) / den);
}

const char *muyu_persist_state_name(uint32_t state)
{
    switch (state) {
    case 1u: return "blank";
    case 2u: return "resumed";
    case 3u: return "fresh";
    case 4u: return "failed/volatile";
    case 6u: return "readonly";
    case 7u: return "kept";
    default: return "unknown";
    }
}

bool muyu_persist_is_volatile(const MuyuPersistInfo *p)
{
    if (!p || !p->valid) {
        return false;
    }
    if (p->has_direct && !p->direct) {
        return true;
    }
    if (p->has_state && (p->state == 4u || p->state == 7u)) {
        return true;
    }
    if (p->unavailable[0] != '\0') {
        return true;
    }
    return false;
}

int muyu_format_persist_status(const MuyuPersistInfo *p, char *buf, size_t cap)
{
    if (!buf || cap == 0u) {
        return -1;
    }
    if (!p || !p->valid) {
        return snprintf(buf, cap, "unknown");
    }
    if (muyu_persist_is_volatile(p)) {
        if (p->unavailable[0] != '\0') {
            if (p->has_state) {
                return snprintf(buf, cap, "VOLATILE (state=%u %s) - %s",
                                p->state, muyu_persist_state_name(p->state), p->unavailable);
            }
            return snprintf(buf, cap, "VOLATILE - %s", p->unavailable);
        }
        if (p->has_state) {
            return snprintf(buf, cap, "VOLATILE (state=%u %s)",
                            p->state, muyu_persist_state_name(p->state));
        }
        return snprintf(buf, cap, "VOLATILE (RAM only)");
    }
    if (p->has_direct && p->direct) {
        if (p->has_state) {
            return snprintf(buf, cap, "OK (direct, %s)", muyu_persist_state_name(p->state));
        }
        return snprintf(buf, cap, "OK (direct)");
    }
    if (p->has_state) {
        return snprintf(buf, cap, "state=%u (%s)", p->state, muyu_persist_state_name(p->state));
    }
    return snprintf(buf, cap, "unknown");
}

bool muyu_parse_thermal(const char *text, MuyuThermalInfo *out)
{
    char val[64];
    int64_t n = 0;
    uint64_t u = 0;
    bool any = false;
    bool has_busy_valid = false;
    bool busy_valid = true;

    if (!text || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->soc_deci_c = INT32_MIN;
    out->cpu_deci_c = INT32_MIN;
    out->gpu_deci_c = INT32_MIN;
    out->ddr_deci_c = INT32_MIN;
    out->pmic_deci_c = INT32_MIN;
    out->load_mw = -1;
    out->battery_pct = -1;
    out->ac = -1;
    out->profile = MUYU_PROFILE_UNKNOWN;

    if (kv_find(text, "valid", val, sizeof(val)) && parse_u64_strict(val, &u)) {
        out->valid_count = (uint32_t)u;
        any = true;
    }
    if (parse_temp_deci_c(text, "soc", &out->soc_deci_c)) {
        any = true;
    }
    if (parse_temp_deci_c(text, "cpu", &out->cpu_deci_c)) {
        any = true;
    }
    if (parse_temp_deci_c(text, "gpu", &out->gpu_deci_c)) {
        any = true;
    }
    if (parse_temp_deci_c(text, "ddr", &out->ddr_deci_c)) {
        any = true;
    }
    /* SM8635 PMIC thermal zone calibration 待对照 muyu 实时 FDT/厂商模块核实. */
    if (parse_temp_deci_c(text, "pmic", &out->pmic_deci_c)) {
        any = true;
    }
    if (kv_find(text, "load_mW", val, sizeof(val)) && parse_i64_strict(val, &n)) {
        if (n >= 0 && n <= 200000) {
            out->load_mw = (int32_t)n;
            any = true;
        }
    }
    if (kv_find(text, "percent", val, sizeof(val)) && parse_i64_strict(val, &n)) {
        if (n >= 0 && n <= 100) {
            out->battery_pct = (int32_t)n;
            any = true;
        }
    }
    if (kv_find(text, "ac", val, sizeof(val)) && parse_i64_strict(val, &n)) {
        if (n == 0 || n == 1) {
            out->ac = (int32_t)n;
            any = true;
        }
    }
    if (kv_find(text, "gpuCap", val, sizeof(val)) && parse_u64_strict(val, &u) && u <= 32u) {
        out->gpu_cap_level = (uint32_t)u;
        out->has_gpu_cap = true;
        any = true;
    }
    if (kv_find(text, "stage", val, sizeof(val)) && parse_u64_strict(val, &u) && u <= 32u) {
        out->thermal_stage = (uint32_t)u;
        out->has_stage = true;
        any = true;
    }
    if (kv_find(text, "live_MHz", val, sizeof(val)) && parse_u32_triplet(val, out->cpu_live_mhz)) {
        out->has_cpu_mhz = true;
        any = true;
    }
    if (kv_find(text, "request_MHz", val, sizeof(val)) && parse_u32_triplet(val, out->cpu_req_mhz)) {
        out->has_cpu_req_mhz = true;
        any = true;
    }
    if (kv_find(text, "busy_valid", val, sizeof(val)) && parse_u64_strict(val, &u)) {
        has_busy_valid = true;
        busy_valid = (u != 0u);
    }
    if ((!has_busy_valid || busy_valid) &&
        kv_find(text, "busy_pct", val, sizeof(val)) &&
        parse_u32_triplet(val, out->cpu_busy_pct)) {
        bool ok = true;
        for (size_t i = 0u; i < MUYU_CONTROL_NUM_CLUSTERS; ++i) {
            if (out->cpu_busy_pct[i] > 100u) {
                ok = false;
                break;
            }
        }
        if (ok) {
            out->has_cpu_busy = true;
            any = true;
        }
    }
    if (kv_find(text, "profile", val, sizeof(val))) {
        MuyuProfile p = muyu_normalize_profile(val);
        if (p != MUYU_PROFILE_UNKNOWN) {
            out->profile = p;
            any = true;
        }
    }
    out->valid = any;
    return any;
}

static bool parse_cpuidle_raw_line(const char *line, MuyuCpuidleSample *out)
{
    char val[64];
    uint64_t cpu_id = 0;
    const char *p = line;
    uint64_t sum_ns = 0;
    uint64_t l3_ns = 0;
    bool saw_state = false;
    bool saw_l3 = false;

    if (!kv_find(line, "cpu", val, sizeof(val)) || !parse_u64_strict(val, &cpu_id)) {
        return false;
    }
    if (cpu_id >= MUYU_CONTROL_MAX_CPUS) {
        return false;
    }

    /* Walk sequential state=<name> ... ns=<u64> segments on the same line. */
    while ((p = strstr(p, "state=")) != NULL) {
        const char *name_start = p + 6;
        const char *name_end = name_start;
        char state_name[32];
        size_t nlen;

        while (*name_end && !isspace((unsigned char)*name_end)) {
            ++name_end;
        }
        nlen = (size_t)(name_end - name_start);
        if (nlen == 0u || nlen >= sizeof(state_name)) {
            p = name_end;
            continue;
        }
        memcpy(state_name, name_start, nlen);
        state_name[nlen] = '\0';

        const char *seg_end = strstr(name_end, "state=");
        const char *ns_pos = strstr(name_end, "ns=");
        if (ns_pos && (!seg_end || ns_pos < seg_end)) {
            const char *vstart = ns_pos + 3;
            const char *vend = vstart;
            char ns_str[32];
            uint64_t ns_val = 0;
            while (*vend && !isspace((unsigned char)*vend)) {
                ++vend;
            }
            size_t vlen = (size_t)(vend - vstart);
            if (vlen > 0u && vlen < sizeof(ns_str)) {
                memcpy(ns_str, vstart, vlen);
                ns_str[vlen] = '\0';
                if (parse_u64_strict(ns_str, &ns_val)) {
                    sum_ns += ns_val;
                    saw_state = true;
                    if (strcmp(state_name, "l3-off") == 0) {
                        l3_ns = ns_val;
                        saw_l3 = true;
                    }
                }
            }
        }
        p = name_end;
    }

    if (!saw_state) {
        return false;
    }
    if (saw_l3) {
        out->l3_off_ns[cpu_id] = l3_ns;
    }
    out->total_ns[cpu_id] = sum_ns;
    if ((uint32_t)(cpu_id + 1u) > out->cpu_count) {
        out->cpu_count = (uint32_t)(cpu_id + 1u);
    }
    return true;
}

static bool parse_cpuidle_text_line(const char *line, double *pct_sum, uint32_t *pct_count)
{
    /* Legacy format: "cpu0 ... state l3-off entries 12 residency 15.0% (...)" */
    if (strncmp(line, "cpu", 3) != 0 || !isdigit((unsigned char)line[3])) {
        return false;
    }
    const char *p = strstr(line, "state l3-off ");
    if (!p) {
        return false;
    }
    const char *r = strstr(p, "residency ");
    if (!r) {
        return false;
    }
    r += 10;
    const char *end = r;
    char num[32];
    double pct = 0.0;

    while (*end && (isdigit((unsigned char)*end) || *end == '.')) {
        ++end;
    }
    size_t nlen = (size_t)(end - r);
    if (nlen == 0u || nlen >= sizeof(num)) {
        return false;
    }
    memcpy(num, r, nlen);
    num[nlen] = '\0';
    if (!parse_double_strict(num, &pct) || pct < 0.0 || pct > 100.0) {
        return false;
    }
    *pct_sum += pct;
    (*pct_count)++;
    return true;
}

bool muyu_parse_cpuidle(const char *text, const MuyuCpuidleSample *prev, MuyuCpuidleSample *out)
{
    char line[512];
    const char *p = text;
    bool parsed_raw = false;
    double text_pct_sum = 0.0;
    uint32_t text_pct_count = 0u;

    if (!text || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    while (*p) {
        size_t len = 0u;
        while (p[len] && p[len] != '\n' && p[len] != '\r') {
            if (len + 1u < sizeof(line)) {
                line[len] = p[len];
            }
            ++len;
        }
        line[(len < sizeof(line)) ? len : (sizeof(line) - 1u)] = '\0';
        p += len;
        while (*p == '\n' || *p == '\r') {
            ++p;
        }
        if (line[0] == '\0') {
            continue;
        }
        if (parse_cpuidle_raw_line(line, out)) {
            parsed_raw = true;
        } else {
            (void)parse_cpuidle_text_line(line, &text_pct_sum, &text_pct_count);
        }
    }

    if (parsed_raw) {
        out->valid = true;
        uint64_t num = 0u;
        uint64_t den = 0u;
        bool use_delta = (prev && prev->valid && prev->cpu_count > 0u);
        for (uint32_t i = 0u; i < out->cpu_count; ++i) {
            if (use_delta && i < prev->cpu_count) {
                if (out->total_ns[i] < prev->total_ns[i] || out->l3_off_ns[i] < prev->l3_off_ns[i]) {
                    /* Counter reset: fall back to cumulative totals. */
                    use_delta = false;
                    num = 0u;
                    den = 0u;
                    break;
                }
                num += out->l3_off_ns[i] - prev->l3_off_ns[i];
                den += out->total_ns[i] - prev->total_ns[i];
            }
        }
        if (!use_delta) {
            for (uint32_t i = 0u; i < out->cpu_count; ++i) {
                num += out->l3_off_ns[i];
                den += out->total_ns[i];
            }
        }
        if (den > 0u) {
            double pct = 100.0 * (double)num / (double)den;
            if (pct < 0.0) {
                pct = 0.0;
            }
            if (pct > 100.0) {
                pct = 100.0;
            }
            out->l3_off_pct = pct;
            out->has_pct = true;
        }
        return true;
    }

    if (text_pct_count > 0u) {
        out->valid = true;
        out->cpu_count = text_pct_count;
        out->l3_off_pct = text_pct_sum / (double)text_pct_count;
        out->has_pct = true;
        return true;
    }
    return false;
}

bool muyu_parse_wifi_irq_stats(const char *text, MuyuWifiIrqInfo *out)
{
    char val[64];
    uint64_t u = 0;
    bool any = false;

    if (!text || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    if (kv_find(text, "enabled", val, sizeof(val)) && parse_u64_strict(val, &u)) {
        out->enabled = (uint32_t)u;
        any = true;
    }
    if (kv_find(text, "attached", val, sizeof(val)) && parse_u64_strict(val, &u)) {
        out->attached = (uint32_t)u;
        any = true;
    }
    if (kv_find(text, "irqs", val, sizeof(val)) && parse_u64_strict(val, &u)) {
        out->irqs = u;
        any = true;
    }
    if (kv_find(text, "empty", val, sizeof(val)) && parse_u64_strict(val, &u)) {
        out->empty = u;
        any = true;
    }
    if (kv_find(text, "storm_fallback", val, sizeof(val)) && parse_u64_strict(val, &u)) {
        out->storm_fallback = (uint32_t)u;
        any = true;
    }
    if (kv_find(text, "msi_mode", val, sizeof(val)) && parse_u64_strict(val, &u)) {
        out->msi_mode = (uint32_t)u;
        any = true;
    } else if (kv_find(text, "mode", val, sizeof(val)) && parse_u64_strict(val, &u)) {
        out->msi_mode = (uint32_t)u;
        any = true;
    }
    out->valid = any;
    return any;
}

void muyu_telemetry_build(const MuyuThermalInfo *thermal,
                          const MuyuBatteryInfo *battery,
                          const MuyuCpuidleSample *cpuidle,
                          const MuyuWifiIrqInfo *wifi,
                          MuyuTelemetry *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->ac = -1;
    out->profile = MUYU_PROFILE_UNKNOWN;

    if (thermal && thermal->valid) {
        if (thermal->soc_deci_c != INT32_MIN) {
            out->has_soc = true;
            out->soc_c = (double)thermal->soc_deci_c / 10.0;
        }
        if (thermal->cpu_deci_c != INT32_MIN) {
            out->has_cpu_temp = true;
            out->cpu_c = (double)thermal->cpu_deci_c / 10.0;
        }
        if (thermal->gpu_deci_c != INT32_MIN) {
            out->has_gpu_temp = true;
            out->gpu_c = (double)thermal->gpu_deci_c / 10.0;
        }
        if (thermal->ddr_deci_c != INT32_MIN) {
            out->has_ddr_temp = true;
            out->ddr_c = (double)thermal->ddr_deci_c / 10.0;
        }
        if (thermal->pmic_deci_c != INT32_MIN) {
            out->has_pmic_temp = true;
            out->pmic_c = (double)thermal->pmic_deci_c / 10.0;
        }
        if (thermal->has_cpu_mhz) {
            out->has_cpu_mhz = true;
            memcpy(out->cpu_live_mhz, thermal->cpu_live_mhz, sizeof(out->cpu_live_mhz));
        }
        if (thermal->has_cpu_req_mhz) {
            out->has_cpu_req_mhz = true;
            memcpy(out->cpu_req_mhz, thermal->cpu_req_mhz, sizeof(out->cpu_req_mhz));
        }
        if (thermal->has_cpu_busy) {
            out->has_cpu_busy = true;
            memcpy(out->cpu_busy_pct, thermal->cpu_busy_pct, sizeof(out->cpu_busy_pct));
        }
        if (thermal->has_gpu_cap) {
            out->has_gpu_cap = true;
            out->gpu_cap_level = thermal->gpu_cap_level;
        }
        if (thermal->has_stage) {
            out->has_stage = true;
            out->thermal_stage = thermal->thermal_stage;
        }
        if (thermal->load_mw >= 0) {
            out->has_load_mw = true;
            out->load_mw = thermal->load_mw;
        }
        if (thermal->battery_pct >= 0) {
            out->has_battery_pct = true;
            out->battery_pct = thermal->battery_pct;
        }
        if (thermal->ac >= 0) {
            out->ac = thermal->ac;
        }
        if (thermal->profile != MUYU_PROFILE_UNKNOWN) {
            out->profile = thermal->profile;
        }
    }

    if (battery && battery->valid) {
        if (battery->percent >= 0) {
            out->has_battery_pct = true;
            out->battery_pct = battery->percent;
        }
        if (battery->voltage_mv > 0) {
            out->has_voltage_mv = true;
            out->voltage_mv = battery->voltage_mv;
        }
        if (battery->ac >= 0) {
            out->ac = battery->ac;
        }
        if (battery->system_load_mw >= 0) {
            out->has_load_mw = true;
            out->load_mw = battery->system_load_mw;
        }
    }

    if (cpuidle && cpuidle->valid && cpuidle->has_pct) {
        out->has_l3_off = true;
        out->l3_off_pct = cpuidle->l3_off_pct;
    }

    if (wifi && wifi->valid) {
        out->has_wifi = true;
        out->wifi_irqs = wifi->irqs;
        out->wifi_empty = wifi->empty;
        out->wifi_mode = wifi->msi_mode;
    }
}

void muyu_telemetry_set_extras(MuyuTelemetry *out,
                               bool has_gpu_max_mhz, uint32_t gpu_max_mhz,
                               const MuyuDisplayInfo *display,
                               const MuyuPersistInfo *persist,
                               bool has_rotate_locked, bool rotate_locked)
{
    if (!out) {
        return;
    }
    out->has_gpu_max_mhz = has_gpu_max_mhz;
    out->gpu_max_mhz = gpu_max_mhz;
    if (display) {
        out->display = *display;
    } else {
        memset(&out->display, 0, sizeof(out->display));
    }
    if (persist) {
        out->persist = *persist;
    } else {
        memset(&out->persist, 0, sizeof(out->persist));
    }
    out->has_rotate_locked = has_rotate_locked;
    out->rotate_locked = rotate_locked;
}

int muyu_format_menubar_title(const MuyuTelemetry *t, char *buf, size_t cap)
{
    char soc[16] = "--";
    char load[16] = "--";
    char batt[16] = "--";
    const char *ram_tag = "";

    if (!t || !buf || cap == 0u) {
        return -1;
    }
    if (t->has_soc) {
        snprintf(soc, sizeof(soc), "%.0f\xc2\xb0", t->soc_c);
    }
    if (t->has_load_mw) {
        snprintf(load, sizeof(load), "%.1fW", (double)t->load_mw / 1000.0);
    }
    if (t->has_battery_pct) {
        snprintf(batt, sizeof(batt), "%d%%%s", t->battery_pct, (t->ac == 1) ? "+" : "");
    }
    if (muyu_persist_is_volatile(&t->persist)) {
        ram_tag = " [RAM]";
    }
    return snprintf(buf, cap, "%s %s %s%s", soc, load, batt, ram_tag);
}

int muyu_format_telemetry_report(const MuyuTelemetry *t, char *buf, size_t cap)
{
    char soc[32] = "--";
    char load[32] = "--";
    char batt[48] = "--";
    char mv[24] = "--";
    const char *ac_str = (t && t->ac == 1) ? "AC" : (t && t->ac == 0) ? "Battery" : "Unknown";
    char l3[24] = "--";
    char wifi[64] = "--";
    char cpu_row[96] = "--";
    char temps_row[128] = "--";
    char gpu_row[96] = "--";
    char disp_row[96] = "--";
    char persist_row[192] = "unknown";
    const char *rot_str = (t && t->has_rotate_locked) ? (t->rotate_locked ? "Locked" : "Auto") : "Unknown";

    if (!t || !buf || cap == 0u) {
        return -1;
    }
    if (t->has_soc) {
        snprintf(soc, sizeof(soc), "%.1f C", t->soc_c);
    }
    if (t->has_load_mw) {
        snprintf(load, sizeof(load), "%d mW", t->load_mw);
    }
    if (t->has_voltage_mv) {
        snprintf(mv, sizeof(mv), "%d mV", t->voltage_mv);
    }
    if (t->has_battery_pct) {
        snprintf(batt, sizeof(batt), "%d%% / %s / %s", t->battery_pct, mv, ac_str);
    } else if (t->has_voltage_mv || t->ac >= 0) {
        snprintf(batt, sizeof(batt), "-- / %s / %s", mv, ac_str);
    }
    if (t->has_l3_off) {
        snprintf(l3, sizeof(l3), "%.1f%%", t->l3_off_pct);
    }
    if (t->has_wifi) {
        snprintf(wifi, sizeof(wifi), "irqs=%" PRIu64 " empty=%" PRIu64 " mode=%u",
                 t->wifi_irqs, t->wifi_empty, t->wifi_mode);
    }
    if (t->has_cpu_mhz && t->has_cpu_busy) {
        snprintf(cpu_row, sizeof(cpu_row), "%u/%u/%u MHz (busy %u/%u/%u%%)",
                 t->cpu_live_mhz[0], t->cpu_live_mhz[1], t->cpu_live_mhz[2],
                 t->cpu_busy_pct[0], t->cpu_busy_pct[1], t->cpu_busy_pct[2]);
    } else if (t->has_cpu_mhz) {
        snprintf(cpu_row, sizeof(cpu_row), "%u/%u/%u MHz",
                 t->cpu_live_mhz[0], t->cpu_live_mhz[1], t->cpu_live_mhz[2]);
    } else if (t->has_cpu_busy) {
        snprintf(cpu_row, sizeof(cpu_row), "busy %u/%u/%u%%",
                 t->cpu_busy_pct[0], t->cpu_busy_pct[1], t->cpu_busy_pct[2]);
    }
    if (t->has_soc || t->has_cpu_temp || t->has_gpu_temp || t->has_ddr_temp || t->has_pmic_temp) {
        char cbuf[16] = "--", gbuf[16] = "--", dbuf[16] = "--", pbuf[16] = "--";
        if (t->has_cpu_temp) snprintf(cbuf, sizeof(cbuf), "%.1f", t->cpu_c);
        if (t->has_gpu_temp) snprintf(gbuf, sizeof(gbuf), "%.1f", t->gpu_c);
        if (t->has_ddr_temp) snprintf(dbuf, sizeof(dbuf), "%.1f", t->ddr_c);
        if (t->has_pmic_temp) snprintf(pbuf, sizeof(pbuf), "%.1f", t->pmic_c);
        snprintf(temps_row, sizeof(temps_row), "CPU %s / GPU %s / DDR %s / PMIC %s C",
                 cbuf, gbuf, dbuf, pbuf);
    }
    {
        char gt[24] = "--";
        char cap_s[32] = "--";
        char lvl[16] = "--";
        if (t->has_gpu_temp) snprintf(gt, sizeof(gt), "%.1f C", t->gpu_c);
        if (t->has_gpu_max_mhz) {
            if (t->gpu_max_mhz == 0u) {
                snprintf(cap_s, sizeof(cap_s), "uncapped (%u MHz)", MUYU_GPU_TOP_OPP_MHZ);
            } else {
                snprintf(cap_s, sizeof(cap_s), "%u MHz", t->gpu_max_mhz);
            }
        }
        if (t->has_gpu_cap) snprintf(lvl, sizeof(lvl), "L%u", t->gpu_cap_level);
        if (t->has_gpu_temp || t->has_gpu_max_mhz || t->has_gpu_cap) {
            snprintf(gpu_row, sizeof(gpu_row), "%s (cap %s / %s)", gt, cap_s, lvl);
        }
    }
    if (t->display.valid) {
        char hz_s[24] = "--";
        char bl_s[40] = "--";
        if (t->display.refresh_hz > 0u) {
            snprintf(hz_s, sizeof(hz_s), "%u Hz", t->display.refresh_hz);
        } else if (t->display.refresh_mhz > 0u) {
            snprintf(hz_s, sizeof(hz_s), "%.2f Hz", (double)t->display.refresh_mhz / 1000.0);
        }
        if (t->display.has_brightness) {
            snprintf(bl_s, sizeof(bl_s), "%d%% (%d/%d)",
                     t->display.brightness_pct, t->display.brightness_code, t->display.brightness_max);
        }
        snprintf(disp_row, sizeof(disp_row), "%s / Brightness %s", hz_s, bl_s);
    }
    (void)muyu_format_persist_status(&t->persist, persist_row, sizeof(persist_row));

    return snprintf(buf, cap,
                    "SoC: %s\n"
                    "CPU 3E/4P/1S: %s\n"
                    "Temps: %s\n"
                    "GPU Adreno 735: %s\n"
                    "Display: %s\n"
                    "SystemLoad: %s\n"
                    "Battery: %s\n"
                    "l3-off: %s\n"
                    "Wi-Fi MBI: %s\n"
                    "Persistence: %s\n"
                    "Rotation: %s\n"
                    "Profile: %s\n",
                    soc, cpu_row, temps_row, gpu_row, disp_row,
                    load, batt, l3, wifi, persist_row, rot_str, muyu_profile_name(t->profile));
}

bool muyu_mailbox_encode_request(unsigned stage0_target_id, uint8_t pair_out[2])
{
    if (!pair_out || !stage0_id_is_request_target(stage0_target_id)) {
        return false;
    }
    stage0_pair_encode((stage0_u8)stage0_target_id, pair_out);
    return true;
}

bool muyu_parse_action_arg(const char *arg, MuyuAction *out)
{
    if (!arg || !out) {
        return false;
    }
    if (strcasecmp(arg, "android") == 0) {
        *out = MUYU_ACTION_REBOOT_ANDROID;
        return true;
    }
    if (strcasecmp(arg, "fastboot") == 0) {
        *out = MUYU_ACTION_REBOOT_FASTBOOT;
        return true;
    }
    if (strcasecmp(arg, "menu") == 0 || strcasecmp(arg, "boot-menu") == 0) {
        *out = MUYU_ACTION_REBOOT_MENU;
        return true;
    }
    if (strcasecmp(arg, "osk") == 0 || strcasecmp(arg, "keyboard") == 0) {
        *out = MUYU_ACTION_TOGGLE_OSK;
        return true;
    }
    if (strcasecmp(arg, "sleep") == 0 || strcasecmp(arg, "s2idle") == 0) {
        *out = MUYU_ACTION_SLEEP_NOW;
        return true;
    }
    if (strncasecmp(arg, "profile:", 8) == 0) {
        switch (muyu_normalize_profile(arg + 8)) {
        case MUYU_PROFILE_PERFORMANCE:
            *out = MUYU_ACTION_PROFILE_PERFORMANCE;
            return true;
        case MUYU_PROFILE_BALANCED:
            *out = MUYU_ACTION_PROFILE_BALANCED;
            return true;
        case MUYU_PROFILE_BATTERY:
            *out = MUYU_ACTION_PROFILE_BATTERY;
            return true;
        default:
            return false;
        }
    }
    return false;
}

bool muyu_build_action(MuyuAction action,
                       const char *muyu_config_path,
                       const char *config_plist_path,
                       MuyuActionPlan *out)
{
    const char *cfg_tool = (muyu_config_path && muyu_config_path[0])
                               ? muyu_config_path
                               : MUYU_CONTROL_DEFAULT_CFG;
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->action = action;

    switch (action) {
    case MUYU_ACTION_REBOOT_ANDROID:
        out->uses_mailbox = true;
        out->requires_reboot = true;
        out->requires_confirm = true;
        out->stage0_target_id = STAGE0_ID_ANDROID;
        (void)muyu_mailbox_encode_request(STAGE0_ID_ANDROID, out->sdam_pair);
        out->mailbox_service = MUYU_CONTROL_MAILBOX_SVC;
        out->mailbox_key = "request-next";
        out->mailbox_value = "android";
        out->argv[0] = MUYU_CONTROL_BOOT_SWITCH;
        out->argv[1] = "next";
        out->argv[2] = "android";
        out->argc = 3u;
        out->summary = "Reboot to Android (Stage 0 SDAM2 one-shot)";
        return true;

    case MUYU_ACTION_REBOOT_FASTBOOT:
        out->uses_mailbox = true;
        out->requires_reboot = true;
        out->requires_confirm = true;
        out->stage0_target_id = STAGE0_ID_FASTBOOT;
        (void)muyu_mailbox_encode_request(STAGE0_ID_FASTBOOT, out->sdam_pair);
        out->mailbox_service = MUYU_CONTROL_MAILBOX_SVC;
        out->mailbox_key = "request-next";
        out->mailbox_value = "fastboot";
        out->argv[0] = MUYU_CONTROL_BOOT_SWITCH;
        out->argv[1] = "next";
        out->argv[2] = "fastboot";
        out->argc = 3u;
        out->summary = "Reboot to Fastboot (Stage 0 SDAM2 one-shot)";
        return true;

    case MUYU_ACTION_REBOOT_MENU:
        out->uses_mailbox = true;
        out->requires_reboot = true;
        out->requires_confirm = true;
        out->stage0_target_id = STAGE0_ID_MENU;
        (void)muyu_mailbox_encode_request(STAGE0_ID_MENU, out->sdam_pair);
        out->mailbox_service = MUYU_CONTROL_MAILBOX_SVC;
        out->mailbox_key = "request-next";
        out->mailbox_value = "menu";
        out->argv[0] = MUYU_CONTROL_BOOT_SWITCH;
        out->argv[1] = "next";
        out->argv[2] = "menu";
        out->argc = 3u;
        out->summary = "Reboot to Boot Menu (Stage 0 SDAM2 one-shot)";
        out->confirm_detail =
            "The tablet will restart into the UEFI boot menu. "
            "Use volume/power keys (or touch) to choose macOS, Android, Linux, "
            "Fastboot, or Install and update.";
        return true;

    case MUYU_ACTION_TOGGLE_OSK:
        out->uses_notification = true;
        out->notification_name = MUYU_TOUCH_KEYBOARD_TOGGLE_NOTIFY;
        out->summary = "Toggle Touch Keyboard";
        return true;

    case MUYU_ACTION_SLEEP_NOW:
        out->argv[0] = MUYU_CONTROL_PMSET;
        out->argv[1] = "sleepnow";
        out->argc = 2u;
        out->summary = "Enter s2idle now (pmset sleepnow)";
        return true;

    case MUYU_ACTION_PROFILE_PERFORMANCE:
    case MUYU_ACTION_PROFILE_BALANCED:
    case MUYU_ACTION_PROFILE_BATTERY: {
        const char *prof = (action == MUYU_ACTION_PROFILE_PERFORMANCE) ? "Performance"
                         : (action == MUYU_ACTION_PROFILE_BALANCED)    ? "Balanced"
                                                                       : "Battery";
        size_t i = 0u;
        out->argv[i++] = "/usr/bin/env";
        out->argv[i++] = "python3";
        out->argv[i++] = cfg_tool;
        if (config_plist_path && config_plist_path[0]) {
            out->argv[i++] = "--file";
            out->argv[i++] = config_plist_path;
        }
        out->argv[i++] = "profile";
        out->argv[i++] = prof;
        out->argc = i;
        out->summary = (action == MUYU_ACTION_PROFILE_PERFORMANCE) ? "Switch profile to Performance"
                     : (action == MUYU_ACTION_PROFILE_BALANCED)    ? "Switch profile to Balanced"
                                                                   : "Switch profile to Battery";
        return true;
    }

    default:
        return false;
    }
}

bool muyu_parse_gpu_cap_arg(const char *arg, uint32_t *mhz_out)
{
    uint64_t v = 0;
    if (!arg || !mhz_out || strncasecmp(arg, "gpu-cap:", 8) != 0) {
        return false;
    }
    if (!parse_u64_strict(arg + 8, &v) || v > UINT32_MAX || !muyu_is_valid_gpu_cap_mhz((uint32_t)v)) {
        return false;
    }
    *mhz_out = (uint32_t)v;
    return true;
}

bool muyu_build_gpu_cap_action(uint32_t mhz,
                               char arg_buf[], size_t arg_cap,
                               MuyuActionPlan *out)
{
    if (!arg_buf || arg_cap == 0u || !out || !muyu_is_valid_gpu_cap_mhz(mhz)) {
        return false;
    }
    int n = snprintf(arg_buf, arg_cap, "%s=%u", MUYU_GPU_MAX_MHZ_SYSCTL, mhz);
    if (n < 0 || (size_t)n >= arg_cap) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->requires_admin = true;
    out->argv[0] = MUYU_CONTROL_SYSCTL;
    out->argv[1] = "-w";
    out->argv[2] = arg_buf;
    out->argc = 3u;
    out->summary = (mhz == 0u) ? "Set GPU frequency ceiling to uncapped (1100 MHz)"
                               : "Set GPU frequency ceiling (machdep.muyu_gpu_max_mhz)";
    return true;
}

int muyu_format_action_plan(const MuyuActionPlan *plan, char *buf, size_t cap)
{
    int n;
    size_t used = 0u;

    if (!plan || !buf || cap == 0u) {
        return -1;
    }
    n = snprintf(buf, cap, "action: %s\n", plan->summary ? plan->summary : "?");
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    used = (size_t)n;

    if (plan->uses_mailbox) {
        n = snprintf(buf + used, cap - used,
                     "mailbox: %s %s=%s (stage0_id=%u pair=0x%02x,0x%02x)\n",
                     plan->mailbox_service, plan->mailbox_key, plan->mailbox_value,
                     plan->stage0_target_id, plan->sdam_pair[0], plan->sdam_pair[1]);
        if (n < 0 || (size_t)n >= cap - used) {
            return -1;
        }
        used += (size_t)n;
    }
    if (plan->uses_notification && plan->notification_name) {
        n = snprintf(buf + used, cap - used, "notification: %s\n", plan->notification_name);
        if (n < 0 || (size_t)n >= cap - used) {
            return -1;
        }
        used += (size_t)n;
        return (int)used;
    }

    n = snprintf(buf + used, cap - used, "argv:");
    if (n < 0 || (size_t)n >= cap - used) {
        return -1;
    }
    used += (size_t)n;

    for (size_t i = 0u; i < plan->argc; ++i) {
        n = snprintf(buf + used, cap - used, " %s", plan->argv[i]);
        if (n < 0 || (size_t)n >= cap - used) {
            return -1;
        }
        used += (size_t)n;
    }
    n = snprintf(buf + used, cap - used, "\n");
    if (n < 0 || (size_t)n >= cap - used) {
        return -1;
    }
    return (int)(used + (size_t)n);
}

int muyu_selftest(char *errbuf, size_t errcap)
{
    const char *thermal_sample =
        "ms=12345 valid=8 soc=465 cpu=450 gpu=410 ddr=390 pmic=360 unit=deciC "
        "stage=0 gpuCap=1 profile=balanced ac=1 percent=82 load_mW=3420 "
        "busy_valid=1 busy_pct=12/45/88 live_MHz=1804/2400/3014 request_MHz=1804/2400/3014";
    const char *cpuidle_t0 =
        "cpu=0 ready=1 state=wfi entries=10 ns=100000000 state=l3-off entries=5 ns=100000000\n"
        "cpu=1 ready=1 state=wfi entries=10 ns=100000000 state=l3-off entries=5 ns=100000000\n";
    const char *cpuidle_t1 =
        "cpu=0 ready=1 state=wfi entries=20 ns=200000000 state=l3-off entries=15 ns=500000000\n"
        "cpu=1 ready=1 state=wfi entries=20 ns=200000000 state=l3-off entries=15 ns=500000000\n";
    const char *wifi_sample =
        "enabled=1 attached=1 spi=100 intid=132 irqs=420 empty=12 storm_fallback=0 msi_mode=2 wdt_ms=100";

    MuyuThermalInfo th;
    MuyuCpuidleSample c0, c1;
    MuyuWifiIrqInfo wi;
    MuyuBatteryInfo bt = {true, 82, 4390, 1, 1, 3420};
    MuyuTelemetry tel;
    MuyuActionPlan plan;
    char out[512];

    if (!muyu_parse_thermal(thermal_sample, &th) || th.soc_deci_c != 465 ||
        th.profile != MUYU_PROFILE_BALANCED || !th.has_cpu_mhz ||
        th.cpu_live_mhz[2] != 3014u || !th.has_cpu_busy || th.cpu_busy_pct[1] != 45u ||
        !th.has_gpu_cap || th.gpu_cap_level != 1u) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "thermal parse failed");
        return 1;
    }
    if (!muyu_parse_cpuidle(cpuidle_t0, NULL, &c0) || !muyu_parse_cpuidle(cpuidle_t1, &c0, &c1) ||
        !c1.has_pct || fabs(c1.l3_off_pct - 80.0) > 0.01) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "cpuidle delta failed");
        return 2;
    }
    if (!muyu_parse_wifi_irq_stats(wifi_sample, &wi) || wi.irqs != 420 || wi.empty != 12 || wi.msi_mode != 2) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "wifi parse failed");
        return 3;
    }
    muyu_telemetry_build(&th, &bt, &c1, &wi, &tel);
    if (muyu_format_telemetry_report(&tel, out, sizeof(out)) <= 0 || !strstr(out, "46.5 C") ||
        !strstr(out, "3420 mW") || !strstr(out, "82% / 4390 mV / AC") || !strstr(out, "80.0%") ||
        !strstr(out, "irqs=420 empty=12 mode=2") || !strstr(out, "Balanced")) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "telemetry format failed");
        return 4;
    }
    if (!muyu_build_action(MUYU_ACTION_REBOOT_FASTBOOT, NULL, NULL, &plan) ||
        !plan.uses_mailbox || plan.stage0_target_id != STAGE0_ID_FASTBOOT ||
        (uint8_t)(plan.sdam_pair[0] ^ plan.sdam_pair[1]) != 0xFFu) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "fastboot mailbox plan failed");
        return 5;
    }
    if (!muyu_build_action(MUYU_ACTION_REBOOT_ANDROID, NULL, NULL, &plan) ||
        plan.stage0_target_id != STAGE0_ID_ANDROID ||
        (uint8_t)(plan.sdam_pair[0] ^ plan.sdam_pair[1]) != 0xFFu) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "android mailbox plan failed");
        return 6;
    }
    if (!muyu_build_action(MUYU_ACTION_REBOOT_MENU, NULL, NULL, &plan) ||
        plan.stage0_target_id != STAGE0_ID_MENU ||
        plan.sdam_pair[0] != 0x04u || plan.sdam_pair[1] != 0xFBu ||
        strcmp(plan.mailbox_value, "menu") != 0) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "menu mailbox plan failed");
        return 9;
    }
    if (!muyu_build_action(MUYU_ACTION_TOGGLE_OSK, NULL, NULL, &plan) ||
        !plan.uses_notification ||
        strcmp(plan.notification_name, MUYU_TOUCH_KEYBOARD_TOGGLE_NOTIFY) != 0) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "osk toggle action failed");
        return 10;
    }
    if (!muyu_is_valid_gpu_cap_mhz(0u) || !muyu_is_valid_gpu_cap_mhz(684u) ||
        muyu_is_valid_gpu_cap_mhz(999u)) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "gpu cap preset check failed");
        return 11;
    }
    if (muyu_brightness_pct(17, 17, 2047) != 0 || muyu_brightness_pct(2047, 17, 2047) != 100) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "brightness pct check failed");
        return 12;
    }
    if (!muyu_build_action(MUYU_ACTION_SLEEP_NOW, NULL, NULL, &plan) ||
        plan.argc != 2u || strcmp(plan.argv[1], "sleepnow") != 0) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "sleep action plan failed");
        return 7;
    }
    if (!muyu_build_action(MUYU_ACTION_PROFILE_BATTERY, NULL, NULL, &plan) ||
        plan.argc != 5u || strcmp(plan.argv[4], "Battery") != 0) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "profile action plan failed");
        return 8;
    }
    return 0;
}
