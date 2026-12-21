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

bool muyu_parse_thermal(const char *text, MuyuThermalInfo *out)
{
    char val[64];
    int64_t n = 0;
    uint64_t u = 0;
    bool any = false;

    if (!text || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->soc_deci_c = INT32_MIN;
    out->load_mw = -1;
    out->battery_pct = -1;
    out->ac = -1;
    out->profile = MUYU_PROFILE_UNKNOWN;

    if (kv_find(text, "valid", val, sizeof(val)) && parse_u64_strict(val, &u)) {
        out->valid_count = (uint32_t)u;
        any = true;
    }
    if (kv_find(text, "soc", val, sizeof(val)) && parse_i64_strict(val, &n)) {
        /* Reject sentinel values (e.g. -2049 deciC or uninitialized extremes). */
        if (n >= -400 && n <= 1500) {
            out->soc_deci_c = (int32_t)n;
            any = true;
        }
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

int muyu_format_menubar_title(const MuyuTelemetry *t, char *buf, size_t cap)
{
    char soc[16] = "--";
    char load[16] = "--";
    char batt[16] = "--";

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
    return snprintf(buf, cap, "%s %s %s", soc, load, batt);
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
    return snprintf(buf, cap,
                    "SoC: %s\n"
                    "SystemLoad: %s\n"
                    "Battery: %s\n"
                    "l3-off: %s\n"
                    "Wi-Fi MBI: %s\n"
                    "Profile: %s\n",
                    soc, load, batt, l3, wifi, muyu_profile_name(t->profile));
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
        "ms=12345 valid=8 soc=465 unit=deciC profile=balanced ac=1 percent=82 load_mW=3420";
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

    if (!muyu_parse_thermal(thermal_sample, &th) || th.soc_deci_c != 465 || th.profile != MUYU_PROFILE_BALANCED) {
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
