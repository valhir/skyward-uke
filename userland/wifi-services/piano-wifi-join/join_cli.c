/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host-compilable contract entrypoint for piano-wifi-join.
 * Status: OFFLINE DRAFT — NOT wired into image/ or trustcache; NOT verified on hardware.
 * Never embeds real credentials and never clears or modifies /Library/Keychains/System.keychain.
 */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "join_cli.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *boot_join_status_name(int code)
{
  switch (code) {
    case PianoBootJoinOk: return "ok";
    case PianoBootJoinReadinessTimeout: return "readiness-timeout";
    case PianoBootJoinAssociateFailed: return "associate-failed";
    case PianoBootJoinNoSet20Receipt: return "no-set20-receipt";
    case PianoBootJoinSkipped: return "skipped";
  }
  return "unknown";
}

struct associate_tracker {
  struct piano_boot_join_transport *inner;
  int called;
};

static int track_ready(void *ctx)
{
  struct associate_tracker *tr = (struct associate_tracker *)ctx;
  return tr->inner->ready(tr->inner->context);
}

static uint32_t track_receipt(void *ctx)
{
  struct associate_tracker *tr = (struct associate_tracker *)ctx;
  return tr->inner->receipt(tr->inner->context);
}

static int track_associate(void *ctx)
{
  struct associate_tracker *tr = (struct associate_tracker *)ctx;
  tr->called = 1;
  return tr->inner->associate(tr->inner->context);
}

static void track_pause(void *ctx)
{
  struct associate_tracker *tr = (struct associate_tracker *)ctx;
  tr->inner->pause(tr->inner->context);
}

int piano_join_run(
    const struct piano_join_cli_options *opts,
    struct piano_boot_join_transport *transport,
    struct piano_join_cli_result *out)
{
  struct piano_join_cli_result res;
  memset(&res, 0, sizeof res);
  res.exit_code = 1;
  res.boot_join_status = PianoBootJoinSkipped;
  res.profile_status = PianoProfileIoBadArg;

  if (!opts || !opts->profile_path) {
    if (out) *out = res;
    return res.exit_code;
  }
  FILE *log = opts->log_stream ? opts->log_stream : stderr;
  char err[160];

  if (opts->marker_path) {
    const enum piano_profile_io_status mk = piano_boot_marker_matches_with_uid(
        opts->marker_path, opts->expected_boot_uuid, opts->required_uid, err, sizeof err);
    if (mk != PianoProfileIoOk) {
      res.profile_status = mk;
      fprintf(log, "piano-wifi-join: boot marker rejected (%s): %s\n",
              piano_profile_io_status_name(mk), err);
      if (out) *out = res;
      return res.exit_code;
    }
  }

  struct piano_wifi_profile profile;
  const enum piano_profile_io_status st = piano_profile_io_load_with_uid(
      opts->profile_path, &profile, opts->required_uid, err, sizeof err);
  res.profile_status = st;
  if (st != PianoProfileIoOk) {
    fprintf(log, "piano-wifi-join: profile rejected (%s): %s\n",
            piano_profile_io_status_name(st), err);
    piano_wifi_profile_wipe(&profile);
    if (out) *out = res;
    return res.exit_code;
  }

  res.ssid_len = profile.ssid_len;
  res.psk_given = profile.psk_len ? 1u : 0u;
  res.security = profile.security;

  char summary[160];
  if (piano_profile_io_format_summary(&profile, summary, sizeof summary) == 0) {
    fprintf(log, "piano-wifi-join: profile loaded: %s\n", summary);
  } else {
    fprintf(log, "piano-wifi-join: profile loaded (summary truncated)\n");
  }

  if (opts->dry_run) {
    piano_wifi_profile_wipe(&profile);
    res.exit_code = 0;
    res.boot_join_status = PianoBootJoinSkipped;
    fprintf(log, "piano-wifi-join: dry-run complete (no transport invoked)\n");
    if (out) *out = res;
    return 0;
  }

  if (!transport || !transport->ready || !transport->receipt ||
      !transport->associate || !transport->pause) {
    piano_wifi_profile_wipe(&profile);
    fprintf(log, "piano-wifi-join: no complete transport configured\n");
    if (out) *out = res;
    return 1;
  }

  struct associate_tracker tracker = { .inner = transport, .called = 0 };
  struct piano_boot_join_transport wrapped = {
    .context = &tracker,
    .ready = track_ready,
    .receipt = track_receipt,
    .associate = track_associate,
    .pause = track_pause,
  };
  const int join_rc = piano_boot_join(&wrapped, opts->ready_limit);
  piano_wifi_profile_wipe(&profile);
  res.attempted_associate = tracker.called;
  res.boot_join_status = join_rc;
  res.exit_code = (join_rc == PianoBootJoinOk || join_rc == PianoBootJoinSkipped) ? 0 : (10 + join_rc);
  fprintf(log, "piano-wifi-join: transaction finished status=%d (%s) attempted_associate=%d\n",
          join_rc, boot_join_status_name(join_rc), res.attempted_associate);
  if (out) *out = res;
  return res.exit_code;
}

#if defined(PIANO_WIFI_JOIN_COREWLAN)
/* Intentionally unimplemented stub: isolated behind PIANO_WIFI_JOIN_COREWLAN (OFF by default). */
int piano_wifi_join_corewlan_bind_transport(
    struct piano_boot_join_transport *out,
    const struct piano_wifi_profile *profile)
{
  (void)out;
  (void)profile;
  return -1;
}
#endif

#if !defined(PIANO_WIFI_JOIN_NO_MAIN)
static int parse_unsigned_arg(const char *text, unsigned *out)
{
  if (!text || text[0] == '\0' || text[0] == '-') return -1;
  char *end = NULL;
  errno = 0;
  const unsigned long val = strtoul(text, &end, 10);
  if (errno != 0 || !end || *end != '\0' || val > UINT_MAX) return -1;
  *out = (unsigned)val;
  return 0;
}

int main(int argc, char **argv)
{
  const char *profile_path = PIANO_WIFI_PROFILE_PATH;
  const char *marker_path = NULL;
  const char *boot_uuid = NULL;
  unsigned ready_limit = 30u;
  int validate_only = 0;
  int print_contract = 0;

  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--print-contract") == 0) {
      print_contract = 1;
    } else if (strcmp(argv[i], "--validate-only") == 0) {
      validate_only = 1;
    } else if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
      profile_path = argv[++i];
    } else if (strcmp(argv[i], "--marker") == 0 && i + 1 < argc) {
      marker_path = argv[++i];
    } else if (strcmp(argv[i], "--boot-uuid") == 0 && i + 1 < argc) {
      boot_uuid = argv[++i];
    } else if (strcmp(argv[i], "--ready-limit") == 0 && i + 1 < argc) {
      if (parse_unsigned_arg(argv[++i], &ready_limit) != 0) {
        fprintf(stderr, "piano-wifi-join: invalid --ready-limit\n");
        return 2;
      }
    } else {
      /* Refuse unknown flags (including any attempt to pass SSID/PSK on argv). */
      fprintf(stderr, "piano-wifi-join: unsupported argument\n");
      return 2;
    }
  }

  if (print_contract) {
    printf("{\"component\":\"piano-wifi-join\",\"wired\":false,\"corewlan_enabled\":%s,"
           "\"profile_path\":\"%s\",\"max_profile_bytes\":%u,\"keychain_cleared\":false}\n",
#if defined(PIANO_WIFI_JOIN_COREWLAN)
           "true",
#else
           "false",
#endif
           PIANO_WIFI_PROFILE_PATH,
           (unsigned)PianoWifiProfileMaxBytes);
    return 0;
  }

  if (geteuid() != 0) {
    fprintf(stderr, "piano-wifi-join: must run as root\n");
    return 1;
  }

  struct piano_join_cli_options opts;
  memset(&opts, 0, sizeof opts);
  opts.profile_path = profile_path;
  opts.marker_path = marker_path;
  opts.expected_boot_uuid = boot_uuid;
  opts.required_uid = (uid_t)0;
  opts.ready_limit = ready_limit;
  opts.dry_run = validate_only;
  opts.log_stream = stderr;

  if (validate_only) {
    return piano_join_run(&opts, NULL, NULL);
  }

#if defined(PIANO_WIFI_JOIN_COREWLAN)
  fprintf(stderr, "piano-wifi-join: CoreWLAN backend stub is not implemented\n");
  return 78;
#else
  fprintf(stderr, "piano-wifi-join: offline host build has no CoreWLAN backend enabled\n");
  return 78;
#endif
}
#endif
