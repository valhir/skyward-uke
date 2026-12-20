/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host-compilable, zero-leakage profile file and boot-marker validator for piano-wifi-join.
 * Status: OFFLINE DRAFT — NOT wired into image/ or trustcache; NOT verified on hardware.
 */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "profile_io.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void set_err(char *err_buf, size_t err_cap, const char *msg)
{
  if (!err_buf || err_cap == 0) return;
  snprintf(err_buf, err_cap, "%s", msg ? msg : "unknown error");
}

void piano_profile_io_wipe_bytes(void *buf, size_t len)
{
  volatile uint8_t *p = (volatile uint8_t *)buf;
  if (!p) return;
  for (size_t i = 0; i < len; ++i) p[i] = 0u;
}

const char *piano_profile_io_status_name(enum piano_profile_io_status status)
{
  switch (status) {
    case PianoProfileIoOk: return "ok";
    case PianoProfileIoBadArg: return "bad-arg";
    case PianoProfileIoParentMissing: return "parent-missing";
    case PianoProfileIoParentNotDir: return "parent-not-dir";
    case PianoProfileIoParentBadOwner: return "parent-bad-owner";
    case PianoProfileIoParentBadMode: return "parent-bad-mode";
    case PianoProfileIoFileMissing: return "file-missing";
    case PianoProfileIoIsSymlink: return "is-symlink";
    case PianoProfileIoNotRegular: return "not-regular";
    case PianoProfileIoFileBadOwner: return "file-bad-owner";
    case PianoProfileIoFileBadMode: return "file-bad-mode";
    case PianoProfileIoHardlink: return "hardlink-refused";
    case PianoProfileIoEmpty: return "empty-file";
    case PianoProfileIoTooLarge: return "file-too-large";
    case PianoProfileIoSizeChanged: return "size-changed";
    case PianoProfileIoOpenFailed: return "open-failed";
    case PianoProfileIoReadFailed: return "read-failed";
    case PianoProfileIoControlChar: return "control-char";
    case PianoProfileIoNoTrailingNewline: return "no-trailing-newline";
    case PianoProfileIoParseError: return "parse-error";
    case PianoProfileIoMarkerMismatch: return "marker-mismatch";
  }
  return "unknown";
}

static int split_absolute_path(
    const char *path,
    char *dir_buf,
    size_t dir_cap,
    char *base_buf,
    size_t base_cap)
{
  if (!path || path[0] != '/' || !dir_buf || !base_buf) return -1;
  const size_t len = strlen(path);
  if (len < 2 || path[len - 1] == '/') return -1;
  const char *slash = strrchr(path, '/');
  if (!slash) return -1;
  const char *base = slash + 1;
  const size_t base_len = strlen(base);
  if (base_len == 0 || base_len >= base_cap) return -1;
  if ((base_len == 1 && base[0] == '.') ||
      (base_len == 2 && base[0] == '.' && base[1] == '.')) {
    return -1;
  }

  size_t dir_len = (slash == path) ? 1u : (size_t)(slash - path);
  if (dir_len == 0 || dir_len >= dir_cap) return -1;
  memcpy(dir_buf, path, dir_len);
  dir_buf[dir_len] = '\0';
  memcpy(base_buf, base, base_len + 1u);
  return 0;
}

static enum piano_profile_io_status read_all_bounded(
    int fd,
    uint64_t expected_size,
    uint8_t *buf,
    size_t max_bytes,
    size_t *out_total)
{
  size_t total = 0;
  for (;;) {
    const size_t room = (max_bytes + 1u) - total;
    if (room == 0) return PianoProfileIoTooLarge;
    const ssize_t n = read(fd, buf + total, room);
    if (n < 0) {
      if (errno == EINTR) continue;
      return PianoProfileIoReadFailed;
    }
    if (n == 0) break;
    total += (size_t)n;
    if (total > max_bytes) return PianoProfileIoTooLarge;
  }
  if (total == 0) return PianoProfileIoEmpty;
  if ((uint64_t)total != expected_size) return PianoProfileIoSizeChanged;
  *out_total = total;
  return PianoProfileIoOk;
}

static int has_disallowed_control_bytes(const uint8_t *buf, size_t len)
{
  for (size_t i = 0; i < len; ++i) {
    const uint8_t c = buf[i];
    if (c == 0x00u || c == 0x7fu) return 1;
    if (c == '\r') {
      if (i + 1u >= len || buf[i + 1u] != '\n') return 1;
    } else if (c < 0x20u && c != '\n') {
      return 1;
    }
  }
  return 0;
}

enum piano_profile_io_status piano_profile_io_load_with_uid(
    const char *path,
    struct piano_wifi_profile *out,
    uid_t required_uid,
    char *err_buf,
    size_t err_cap)
{
  if (!path || !out) {
    set_err(err_buf, err_cap, "missing profile path or output buffer");
    return PianoProfileIoBadArg;
  }
  piano_wifi_profile_wipe(out);

  char dir_buf[PATH_MAX];
  char base_buf[NAME_MAX + 1u];
  if (split_absolute_path(path, dir_buf, sizeof dir_buf, base_buf, sizeof base_buf) != 0) {
    set_err(err_buf, err_cap, "profile path must be an absolute path to a file");
    return PianoProfileIoBadArg;
  }

  const int dir_fd = open(dir_buf, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dir_fd < 0) {
    if (errno == ENOENT) {
      set_err(err_buf, err_cap, "profile parent directory missing");
      return PianoProfileIoParentMissing;
    }
    if (errno == ELOOP || errno == ENOTDIR) {
      set_err(err_buf, err_cap, "profile parent is a symlink or not a directory");
      return PianoProfileIoParentNotDir;
    }
    set_err(err_buf, err_cap, "failed to open profile parent directory");
    return PianoProfileIoOpenFailed;
  }

  struct stat dir_st;
  if (fstat(dir_fd, &dir_st) != 0) {
    close(dir_fd);
    set_err(err_buf, err_cap, "failed to fstat profile parent directory");
    return PianoProfileIoOpenFailed;
  }
  if (!S_ISDIR(dir_st.st_mode)) {
    close(dir_fd);
    set_err(err_buf, err_cap, "profile parent is not a directory");
    return PianoProfileIoParentNotDir;
  }
  if (dir_st.st_uid != required_uid) {
    close(dir_fd);
    set_err(err_buf, err_cap, "profile parent directory owner mismatch");
    return PianoProfileIoParentBadOwner;
  }
  if ((dir_st.st_mode & 07777) != 0700) {
    close(dir_fd);
    set_err(err_buf, err_cap, "profile parent directory mode must be 0700");
    return PianoProfileIoParentBadMode;
  }

  const int fd = openat(dir_fd, base_buf, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
  const int open_errno = errno;
  close(dir_fd);
  if (fd < 0) {
    if (open_errno == ELOOP) {
      set_err(err_buf, err_cap, "refusing symlink profile file");
      return PianoProfileIoIsSymlink;
    }
    if (open_errno == ENOENT) {
      set_err(err_buf, err_cap, "profile file missing");
      return PianoProfileIoFileMissing;
    }
    set_err(err_buf, err_cap, "failed to open profile file");
    return PianoProfileIoOpenFailed;
  }

  struct stat st;
  if (fstat(fd, &st) != 0) {
    close(fd);
    set_err(err_buf, err_cap, "failed to fstat profile file");
    return PianoProfileIoOpenFailed;
  }
  if (!S_ISREG(st.st_mode)) {
    close(fd);
    set_err(err_buf, err_cap, "profile path is not a regular file");
    return PianoProfileIoNotRegular;
  }
  if (st.st_uid != required_uid) {
    close(fd);
    set_err(err_buf, err_cap, "profile file owner mismatch");
    return PianoProfileIoFileBadOwner;
  }
  if ((st.st_mode & 07777) != 0600) {
    close(fd);
    set_err(err_buf, err_cap, "profile file mode must be 0600");
    return PianoProfileIoFileBadMode;
  }
  if (st.st_nlink != 1) {
    close(fd);
    set_err(err_buf, err_cap, "refusing hardlinked profile file");
    return PianoProfileIoHardlink;
  }
  if (st.st_size <= 0) {
    close(fd);
    set_err(err_buf, err_cap, "profile file is empty");
    return PianoProfileIoEmpty;
  }
  if ((uint64_t)st.st_size > PianoWifiProfileMaxBytes) {
    close(fd);
    set_err(err_buf, err_cap, "profile file exceeds 4096-byte limit");
    return PianoProfileIoTooLarge;
  }

  uint8_t buf[PianoWifiProfileMaxBytes + 1u];
  size_t total = 0;
  const enum piano_profile_io_status read_st =
      read_all_bounded(fd, (uint64_t)st.st_size, buf, PianoWifiProfileMaxBytes, &total);
  close(fd);
  if (read_st != PianoProfileIoOk) {
    piano_profile_io_wipe_bytes(buf, sizeof buf);
    set_err(err_buf, err_cap, piano_profile_io_status_name(read_st));
    return read_st;
  }

  if (has_disallowed_control_bytes(buf, total)) {
    piano_profile_io_wipe_bytes(buf, sizeof buf);
    set_err(err_buf, err_cap, "profile contains disallowed control byte or stray CR");
    return PianoProfileIoControlChar;
  }
  if (buf[total - 1u] != '\n') {
    piano_profile_io_wipe_bytes(buf, sizeof buf);
    set_err(err_buf, err_cap, "profile last line lacks trailing newline");
    return PianoProfileIoNoTrailingNewline;
  }

  const char *problem = piano_wifi_profile_parse(buf, (uint32_t)total, out);
  piano_profile_io_wipe_bytes(buf, sizeof buf);
  if (problem) {
    piano_wifi_profile_wipe(out);
    set_err(err_buf, err_cap, problem);
    return PianoProfileIoParseError;
  }

  set_err(err_buf, err_cap, "ok");
  return PianoProfileIoOk;
}

enum piano_profile_io_status piano_profile_io_load_default(
    const char *path,
    struct piano_wifi_profile *out,
    char *err_buf,
    size_t err_cap)
{
  return piano_profile_io_load_with_uid(path, out, (uid_t)0, err_buf, err_cap);
}

int piano_profile_io_format_summary(
    const struct piano_wifi_profile *profile,
    char *out_buf,
    size_t out_cap)
{
  if (!profile || !out_buf || out_cap == 0) return -1;
  const int n = snprintf(
      out_buf,
      out_cap,
      "ssid_len=%u security=%s psk_given=%d bssid_given=%d mac_given=%d",
      (unsigned)profile->ssid_len,
      piano_wifi_security_name(profile->security),
      profile->psk_len ? 1 : 0,
      (profile->flags & PianoWifiProfileBssid) ? 1 : 0,
      (profile->flags & PianoWifiProfileMac) ? 1 : 0);
  if (n < 0 || (size_t)n >= out_cap) return -1;
  return 0;
}

static int is_hex_char(uint8_t c)
{
  return (c >= '0' && c <= '9') ||
         (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

int piano_boot_uuid_is_valid(const char *uuid)
{
  if (!uuid || strlen(uuid) != 36u) return 0;
  for (size_t i = 0; i < 36u; ++i) {
    if (i == 8u || i == 13u || i == 18u || i == 23u) {
      if (uuid[i] != '-') return 0;
    } else if (!is_hex_char((uint8_t)uuid[i])) {
      return 0;
    }
  }
  return 1;
}

enum piano_profile_io_status piano_boot_marker_matches_with_uid(
    const char *marker_path,
    const char *expected_uuid,
    uid_t required_uid,
    char *err_buf,
    size_t err_cap)
{
  if (!marker_path || marker_path[0] != '/' || !piano_boot_uuid_is_valid(expected_uuid)) {
    set_err(err_buf, err_cap, "invalid boot marker path or expected UUID");
    return PianoProfileIoBadArg;
  }

  const int fd = open(marker_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0) {
    if (errno == ELOOP) {
      set_err(err_buf, err_cap, "refusing symlink boot marker");
      return PianoProfileIoIsSymlink;
    }
    if (errno == ENOENT) {
      set_err(err_buf, err_cap, "boot marker missing");
      return PianoProfileIoFileMissing;
    }
    set_err(err_buf, err_cap, "failed to open boot marker");
    return PianoProfileIoOpenFailed;
  }

  struct stat st;
  if (fstat(fd, &st) != 0) {
    close(fd);
    set_err(err_buf, err_cap, "failed to fstat boot marker");
    return PianoProfileIoOpenFailed;
  }
  if (!S_ISREG(st.st_mode)) {
    close(fd);
    set_err(err_buf, err_cap, "boot marker is not a regular file");
    return PianoProfileIoNotRegular;
  }
  if (st.st_uid != required_uid) {
    close(fd);
    set_err(err_buf, err_cap, "boot marker owner mismatch");
    return PianoProfileIoFileBadOwner;
  }
  if ((st.st_mode & 07777) != 0600) {
    close(fd);
    set_err(err_buf, err_cap, "boot marker mode must be 0600");
    return PianoProfileIoFileBadMode;
  }
  if (st.st_nlink != 1) {
    close(fd);
    set_err(err_buf, err_cap, "refusing hardlinked boot marker");
    return PianoProfileIoHardlink;
  }
  if (st.st_size <= 0) {
    close(fd);
    set_err(err_buf, err_cap, "boot marker is empty");
    return PianoProfileIoEmpty;
  }
  if ((uint64_t)st.st_size > PianoWifiBootMarkerMaxBytes) {
    close(fd);
    set_err(err_buf, err_cap, "boot marker too large");
    return PianoProfileIoTooLarge;
  }

  uint8_t buf[PianoWifiBootMarkerMaxBytes + 1u];
  size_t total = 0;
  const enum piano_profile_io_status read_st =
      read_all_bounded(fd, (uint64_t)st.st_size, buf, PianoWifiBootMarkerMaxBytes, &total);
  close(fd);
  if (read_st != PianoProfileIoOk) {
    piano_profile_io_wipe_bytes(buf, sizeof buf);
    set_err(err_buf, err_cap, piano_profile_io_status_name(read_st));
    return read_st;
  }

  if (total == 37u && buf[36] == '\n') {
    total = 36u;
  }
  const int matched = (total == 36u && memcmp(buf, expected_uuid, 36u) == 0);
  piano_profile_io_wipe_bytes(buf, sizeof buf);
  if (!matched) {
    set_err(err_buf, err_cap, "boot marker UUID mismatch");
    return PianoProfileIoMarkerMismatch;
  }
  set_err(err_buf, err_cap, "ok");
  return PianoProfileIoOk;
}
