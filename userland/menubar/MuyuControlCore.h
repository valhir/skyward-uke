/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C11 telemetry parsing, formatting, and Stage 0 mailbox / action plan
 * logic for MuyuControl (Xiaomi Pad 7 Pro / muyu, SM8635).
 * Zero Apple/AppKit/Foundation dependencies so host unit tests compile cleanly.
 */
#ifndef MUYU_CONTROL_CORE_H
#define MUYU_CONTROL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MUYU_CONTROL_MAX_CPUS      8u
#define MUYU_CONTROL_MAX_ARGV      8u
#define MUYU_CONTROL_DEFAULT_CFG   "/usr/local/bin/muyu-config"
#define MUYU_CONTROL_BOOT_SWITCH   "/usr/local/bin/boot-switch"
#define MUYU_CONTROL_PMSET         "/usr/bin/pmset"
#define MUYU_CONTROL_MAILBOX_SVC   "ErhaiBootMailbox"

typedef enum {
    MUYU_PROFILE_UNKNOWN = 0,
    MUYU_PROFILE_PERFORMANCE,
    MUYU_PROFILE_BALANCED,
    MUYU_PROFILE_BATTERY,
} MuyuProfile;

typedef enum {
    MUYU_ACTION_REBOOT_ANDROID = 0,
    MUYU_ACTION_REBOOT_FASTBOOT,
    MUYU_ACTION_SLEEP_NOW,
    MUYU_ACTION_PROFILE_PERFORMANCE,
    MUYU_ACTION_PROFILE_BALANCED,
    MUYU_ACTION_PROFILE_BATTERY,
} MuyuAction;

typedef struct {
    bool valid;
    uint32_t valid_count;
    int32_t soc_deci_c;      /* SoC max temperature in deci-degrees C */
    int32_t load_mw;         /* SystemLoad in mW (-1 if unavailable) */
    int32_t battery_pct;     /* 0..100 (-1 if unavailable) */
    int32_t ac;              /* 0 = battery, 1 = AC, -1 = unknown */
    MuyuProfile profile;
} MuyuThermalInfo;

typedef struct {
    bool valid;
    uint32_t cpu_count;
    uint64_t l3_off_ns[MUYU_CONTROL_MAX_CPUS];
    uint64_t total_ns[MUYU_CONTROL_MAX_CPUS];
    double l3_off_pct;       /* aggregate l3-off residency % (0..100) */
    bool has_pct;            /* true when l3_off_pct was computed or parsed directly */
} MuyuCpuidleSample;

typedef struct {
    bool valid;
    uint32_t enabled;
    uint32_t attached;
    uint32_t msi_mode;
    uint32_t storm_fallback;
    uint64_t irqs;
    uint64_t empty;
} MuyuWifiIrqInfo;

typedef struct {
    bool valid;
    int32_t percent;         /* 0..100 (-1 if unavailable) */
    int32_t voltage_mv;      /* battery voltage in mV (-1 if unavailable) */
    int32_t ac;              /* 0 = battery, 1 = AC, -1 = unknown */
    int32_t charging;        /* 0/1 (-1 if unknown) */
    int32_t system_load_mw;  /* PowerTelemetryData.SystemLoad in mW (-1 if unavailable) */
} MuyuBatteryInfo;

typedef struct {
    bool has_soc;
    double soc_c;
    bool has_load_mw;
    int32_t load_mw;
    bool has_battery_pct;
    int32_t battery_pct;
    bool has_voltage_mv;
    int32_t voltage_mv;
    int32_t ac;              /* 0 = battery, 1 = AC, -1 = unknown */
    bool has_l3_off;
    double l3_off_pct;
    bool has_wifi;
    uint64_t wifi_irqs;
    uint64_t wifi_empty;
    uint32_t wifi_mode;
    MuyuProfile profile;
} MuyuTelemetry;

typedef struct {
    MuyuAction action;
    bool uses_mailbox;
    bool requires_reboot;
    bool requires_confirm;
    unsigned stage0_target_id;     /* enum stage0_id when uses_mailbox */
    uint8_t sdam_pair[2];          /* [target, ~target] when uses_mailbox */
    const char *mailbox_service;   /* "ErhaiBootMailbox" when uses_mailbox */
    const char *mailbox_key;       /* "request-next" when uses_mailbox */
    const char *mailbox_value;     /* "android" | "fastboot" when uses_mailbox */
    size_t argc;
    const char *argv[MUYU_CONTROL_MAX_ARGV + 1u]; /* NULL-terminated argv */
    const char *summary;
} MuyuActionPlan;

/* Profile helpers */
MuyuProfile muyu_normalize_profile(const char *raw);
const char *muyu_profile_name(MuyuProfile profile);

/* Sysctl / IORegistry parsers */
bool muyu_parse_thermal(const char *text, MuyuThermalInfo *out);
bool muyu_parse_cpuidle(const char *text, const MuyuCpuidleSample *prev, MuyuCpuidleSample *out);
bool muyu_parse_wifi_irq_stats(const char *text, MuyuWifiIrqInfo *out);

/* Merge raw snapshots into unified display model */
void muyu_telemetry_build(const MuyuThermalInfo *thermal,
                          const MuyuBatteryInfo *battery,
                          const MuyuCpuidleSample *cpuidle,
                          const MuyuWifiIrqInfo *wifi,
                          MuyuTelemetry *out);

/* Formatting */
int muyu_format_menubar_title(const MuyuTelemetry *t, char *buf, size_t cap);
int muyu_format_telemetry_report(const MuyuTelemetry *t, char *buf, size_t cap);
int muyu_format_action_plan(const MuyuActionPlan *plan, char *buf, size_t cap);

/* Stage 0 mailbox encoding & one-click action plan builder */
bool muyu_mailbox_encode_request(unsigned stage0_target_id, uint8_t pair_out[2]);
bool muyu_parse_action_arg(const char *arg, MuyuAction *out);
bool muyu_build_action(MuyuAction action,
                       const char *muyu_config_path,
                       const char *config_plist_path,
                       MuyuActionPlan *out);

/* Deterministic offline self-test (returns 0 on pass, non-zero on failure). */
int muyu_selftest(char *errbuf, size_t errcap);

#ifdef __cplusplus
}
#endif

#endif /* MUYU_CONTROL_CORE_H */
