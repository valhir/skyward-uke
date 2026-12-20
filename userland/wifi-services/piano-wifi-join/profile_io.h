/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host-compilable, zero-leakage profile file and boot-marker validator for piano-wifi-join.
 * Status: OFFLINE DRAFT — NOT wired into image/ or trustcache; NOT verified on hardware.
 * Never logs any byte of SSID, PSK, BSSID, MAC, or raw profile file content.
 */
#pragma once
#include "WifiProfile.h"
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
  PianoWifiProfileMaxBytes = 4096u,
  PianoWifiBootMarkerMaxBytes = 128u
};

#define PIANO_WIFI_JOIN_BOOT_MARKER_PATH "/var/run/piano-airportd-kick"

enum piano_profile_io_status {
  PianoProfileIoOk = 0,
  PianoProfileIoBadArg = 1,
  PianoProfileIoParentMissing = 2,
  PianoProfileIoParentNotDir = 3,
  PianoProfileIoParentBadOwner = 4,
  PianoProfileIoParentBadMode = 5,
  PianoProfileIoFileMissing = 6,
  PianoProfileIoIsSymlink = 7,
  PianoProfileIoNotRegular = 8,
  PianoProfileIoFileBadOwner = 9,
  PianoProfileIoFileBadMode = 10,
  PianoProfileIoHardlink = 11,
  PianoProfileIoEmpty = 12,
  PianoProfileIoTooLarge = 13,
  PianoProfileIoSizeChanged = 14,
  PianoProfileIoOpenFailed = 15,
  PianoProfileIoReadFailed = 16,
  PianoProfileIoControlChar = 17,
  PianoProfileIoNoTrailingNewline = 18,
  PianoProfileIoParseError = 19,
  PianoProfileIoMarkerMismatch = 20
};

void piano_profile_io_wipe_bytes(void *buf, size_t len);
const char *piano_profile_io_status_name(enum piano_profile_io_status status);

/* Validate and parse a profile file owned by `required_uid` (0 in production):
 *   - parent directory opened with O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC,
 *     fstat checked for S_ISDIR, st_uid == required_uid, exact mode 0700;
 *   - leaf opened via openat(dir_fd, ..., O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK),
 *     fstat checked for S_ISREG, st_uid == required_uid, exact mode 0600, st_nlink == 1,
 *     1 <= st_size <= 4096;
 *   - raw buffer checked against NUL/control bytes and stray CR, parsed via
 *     piano_wifi_profile_parse(), and wiped unconditionally before return.
 */
enum piano_profile_io_status piano_profile_io_load_with_uid(
    const char *path,
    struct piano_wifi_profile *out,
    uid_t required_uid,
    char *err_buf,
    size_t err_cap);

enum piano_profile_io_status piano_profile_io_load_default(
    const char *path,
    struct piano_wifi_profile *out,
    char *err_buf,
    size_t err_cap);

/* Format metadata-only summary (lengths, security label, presence flags only; no secrets). */
int piano_profile_io_format_summary(
    const struct piano_wifi_profile *profile,
    char *out_buf,
    size_t out_cap);

/* Validate canonical 8-4-4-4-12 hex UUID string format. */
int piano_boot_uuid_is_valid(const char *uuid);

/* Verify boot marker file (O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, S_ISREG, required_uid,
 * exact mode 0600, st_nlink == 1) matches `expected_uuid` (with optional single '\n').
 */
enum piano_profile_io_status piano_boot_marker_matches_with_uid(
    const char *marker_path,
    const char *expected_uuid,
    uid_t required_uid,
    char *err_buf,
    size_t err_cap);

#ifdef __cplusplus
}
#endif
