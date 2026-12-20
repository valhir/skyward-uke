/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host-compilable contract entrypoint for piano-wifi-join.
 * Status: OFFLINE DRAFT — NOT wired into image/ or trustcache; NOT verified on hardware.
 * Never embeds real credentials and never clears or modifies /Library/Keychains/System.keychain.
 */
#pragma once
#include "BootJoin.h"
#include "profile_io.h"
#include <stdio.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

struct piano_join_cli_options {
  const char *profile_path;
  const char *marker_path;        /* optional; checked when non-NULL */
  const char *expected_boot_uuid; /* required when marker_path != NULL */
  uid_t required_uid;             /* 0 in production */
  unsigned ready_limit;
  int dry_run;                    /* validate profile & log metadata only; skip transport */
  FILE *log_stream;               /* defaults to stderr when NULL */
};

struct piano_join_cli_result {
  int exit_code;
  int boot_join_status;
  enum piano_profile_io_status profile_status;
  int attempted_associate;
  uint8_t ssid_len;
  uint8_t psk_given;
  uint8_t security;
};

/* Run the piano-wifi-join contract flow with an injected transport.
 * Wipes the parsed profile before returning on every code path.
 */
int piano_join_run(
    const struct piano_join_cli_options *opts,
    struct piano_boot_join_transport *transport,
    struct piano_join_cli_result *out);

#if defined(PIANO_WIFI_JOIN_COREWLAN)
/* Device-side CoreWLAN integration boundary (DEFAULT OFF — NOT built, NOT wired,
 * NOT implemented, and NOT verified on hardware).
 *
 * Preconditions before implementing/enabling:
 *   1. Investigate apfs_keybag_init err=2 on data-persist=2 without clearing
 *      /Library/Keychains/System.keychain.
 *   2. Confirm airportd natural adoption (piano-wifi-airportd-adopted) and
 *      CoreWLAN/locationd boot ordering on target hardware.
 *   3. Verify pure-RAM piano-wifi-supplicant handshake and machdep.piano_wifi_join_current.
 */
int piano_wifi_join_corewlan_bind_transport(
    struct piano_boot_join_transport *out,
    const struct piano_wifi_profile *profile);
#endif

#ifdef __cplusplus
}
#endif
