// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for userland/power-bridge/muyu-power-bridge.m (compiled with -DMUYU_POWER_BRIDGE_NO_MAIN).

#import <Foundation/Foundation.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MUYU_POWER_BRIDGE_NO_MAIN 1
#include "muyu-power-bridge.m"

static void test_resolver_precedence(void) {
    const char *reason = NULL;
    muyu_power_inputs_t in;

    // Default -> auto
    memset(&in, 0, sizeof(in));
    in.mode_override = -1;
    assert(muyu_resolve_power_mode(&in, &reason) == MUYU_PM_AUTO);
    assert(strcmp(reason, "auto") == 0);

    // MuyuCore profile fallback when neither notify nor PowerManagement plist sets a mode
    memset(&in, 0, sizeof(in));
    in.mode_override = -1;
    in.muyucore_profile_valid = 1;
    in.muyucore_profile_mode = MUYU_PM_LOW_POWER;
    assert(muyu_resolve_power_mode(&in, &reason) == MUYU_PM_LOW_POWER);
    assert(strcmp(reason, "muyucore:Battery") == 0);

    in.muyucore_profile_mode = MUYU_PM_HIGH_POWER;
    assert(muyu_resolve_power_mode(&in, &reason) == MUYU_PM_HIGH_POWER);
    assert(strcmp(reason, "muyucore:Performance") == 0);

    in.muyucore_profile_mode = MUYU_PM_AUTO;
    assert(muyu_resolve_power_mode(&in, &reason) == MUYU_PM_AUTO);
    assert(strcmp(reason, "muyucore:Balanced") == 0);

    // PowerManagement plist overrides MuyuCore profile
    in.plist_low_valid = 1;
    in.plist_low_value = 1;
    in.muyucore_profile_mode = MUYU_PM_HIGH_POWER;
    assert(muyu_resolve_power_mode(&in, &reason) == MUYU_PM_LOW_POWER);
    assert(strcmp(reason, "plist:LowPowerMode") == 0);

    // Live powerd notify overrides plist and MuyuCore profile
    in.notify_high_valid = 1;
    in.notify_high_state = 1;
    assert(muyu_resolve_power_mode(&in, &reason) == MUYU_PM_HIGH_POWER);
    assert(strcmp(reason, "notify:highpowermode") == 0);

    // notify:lowpowermode takes priority over notify:highpowermode
    in.notify_low_valid = 1;
    in.notify_low_state = 1;
    assert(muyu_resolve_power_mode(&in, &reason) == MUYU_PM_LOW_POWER);
    assert(strcmp(reason, "notify:lowpowermode") == 0);

    // Explicit CLI override wins over everything
    in.mode_override = MUYU_PM_AUTO;
    assert(muyu_resolve_power_mode(&in, &reason) == MUYU_PM_AUTO);
    assert(strcmp(reason, "override") == 0);
}

static void test_profile_parsing(void) {
    int mode = -1;
    assert(muyu_profile_name_to_mode("Performance", &mode) && mode == MUYU_PM_HIGH_POWER);
    assert(muyu_profile_name_to_mode("performance", &mode) && mode == MUYU_PM_HIGH_POWER);
    assert(muyu_profile_name_to_mode("性能", &mode) && mode == MUYU_PM_HIGH_POWER);
    assert(muyu_profile_name_to_mode("Balanced", &mode) && mode == MUYU_PM_AUTO);
    assert(muyu_profile_name_to_mode("平衡", &mode) && mode == MUYU_PM_AUTO);
    assert(muyu_profile_name_to_mode("Battery", &mode) && mode == MUYU_PM_LOW_POWER);
    assert(muyu_profile_name_to_mode("续航", &mode) && mode == MUYU_PM_LOW_POWER);
    assert(!muyu_profile_name_to_mode("Turbo", &mode));
    assert(!muyu_profile_name_to_mode("", &mode));
    assert(!muyu_profile_name_to_mode(NULL, &mode));

    char buf[64];
    assert(muyu_parse_applied_profile(
        "cfg=plist profile=Balanced ba=+0/~0 nv=+0/-0", buf, sizeof(buf)));
    assert(strcmp(buf, "Balanced") == 0);
    assert(muyu_parse_applied_profile("profile=Battery", buf, sizeof(buf)));
    assert(strcmp(buf, "Battery") == 0);
    assert(muyu_parse_applied_profile("  profile=Performance\n", buf, sizeof(buf)));
    assert(strcmp(buf, "Performance") == 0);
    assert(!muyu_parse_applied_profile("cfg=fallback ba=+0/~0", buf, sizeof(buf)));
    assert(!muyu_parse_applied_profile("profile=", buf, sizeof(buf)));
    assert(!muyu_parse_applied_profile("profile=VeryLongName", buf, 5));
}

static void test_plist_readers(void) {
    @autoreleasepool {
        char pm_path[] = "/tmp/muyu-pm-test-XXXXXX";
        int fd = mkstemp(pm_path);
        assert(fd >= 0);
        close(fd);
        NSDictionary *pm = @{
            @"AC Power": @{@"HighPowerMode": @1},
            @"Battery Power": @{@"LowPowerMode": @1},
        };
        NSData *pmData = [NSPropertyListSerialization dataWithPropertyList:pm
                                                                    format:NSPropertyListXMLFormat_v1_0
                                                                   options:0
                                                                     error:NULL];
        assert(pmData && [pmData writeToFile:[NSString stringWithUTF8String:pm_path] atomically:YES]);

        muyu_power_inputs_t ac_in;
        memset(&ac_in, 0, sizeof(ac_in));
        ac_in.mode_override = -1;
        muyu_merge_plist_file(pm_path, MUYU_POWER_SOURCE_AC, &ac_in);
        assert(ac_in.plist_high_valid == 1 && ac_in.plist_high_value == 1);
        assert(muyu_resolve_power_mode(&ac_in, NULL) == MUYU_PM_HIGH_POWER);

        muyu_power_inputs_t bat_in;
        memset(&bat_in, 0, sizeof(bat_in));
        bat_in.mode_override = -1;
        muyu_merge_plist_file(pm_path, MUYU_POWER_SOURCE_BATTERY, &bat_in);
        assert(bat_in.plist_low_valid == 1 && bat_in.plist_low_value == 1);
        assert(muyu_resolve_power_mode(&bat_in, NULL) == MUYU_PM_LOW_POWER);

        unlink(pm_path);

        char cfg_path[] = "/tmp/muyu-cfg-test-XXXXXX";
        fd = mkstemp(cfg_path);
        assert(fd >= 0);
        close(fd);
        NSDictionary *cfg = @{
            @"Misc": @{
                @"Boot": @{
                    @"Profile": @"Battery",
                },
            },
        };
        NSData *cfgData = [NSPropertyListSerialization dataWithPropertyList:cfg
                                                                     format:NSPropertyListXMLFormat_v1_0
                                                                    options:0
                                                                      error:NULL];
        assert(cfgData && [cfgData writeToFile:[NSString stringWithUTF8String:cfg_path] atomically:YES]);

        int mode = -1;
        assert(muyu_read_config_plist_profile(cfg_path, &mode));
        assert(mode == MUYU_PM_LOW_POWER);
        assert(!muyu_read_config_plist_profile("/nonexistent/muyu-config.plist", &mode));
        unlink(cfg_path);
    }
}

int main(void) {
    test_resolver_precedence();
    test_profile_parsing();
    test_plist_readers();
    printf("muyu-power-bridge host unit tests: ALL PASSED\n");
    return 0;
}
