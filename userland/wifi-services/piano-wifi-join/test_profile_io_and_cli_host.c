/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host contract tests for profile_io.{h,c} and join_cli.{h,c}.
 * Uses synthetic temporary files and mock transport callbacks only (no real secrets,
 * never touches /Library/Keychains/System.keychain or hardware).
 */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "join_cli.h"
#include "profile_io.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *kSyntheticUuid = "11111111-2222-3333-4444-555555555555";
static const char *kOtherUuid = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";
static const char *kFakeSsid = "synthetic-net-01";
static const char *kFakePsk = "fake-passphrase-for-host-test";
static const char *kFakeHexKey =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static void make_temp_dir(char *buf, size_t cap)
{
  const int n = snprintf(buf, cap, "/tmp/piano-wifi-join-test.XXXXXX");
  assert(n > 0 && (size_t)n < cap);
  assert(mkdtemp(buf) != NULL);
  assert(chmod(buf, 0700) == 0);
}

static void write_file_exact(const char *path, const uint8_t *data, size_t len, mode_t mode)
{
  const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
  assert(fd >= 0);
  size_t off = 0;
  while (off < len) {
    const ssize_t w = write(fd, data + off, len - off);
    assert(w > 0);
    off += (size_t)w;
  }
  assert(fchmod(fd, mode) == 0);
  assert(close(fd) == 0);
}

static void join_path(char *out, size_t cap, const char *dir, const char *name)
{
  const int n = snprintf(out, cap, "%s/%s", dir, name);
  assert(n > 0 && (size_t)n < cap);
}

static void read_tmpfile(FILE *f, char *out, size_t cap)
{
  assert(fflush(f) == 0);
  assert(fseek(f, 0, SEEK_SET) == 0);
  const size_t n = fread(out, 1, cap - 1u, f);
  out[n] = '\0';
}

static void assert_no_secret_in(const char *text)
{
  assert(strstr(text, kFakeSsid) == NULL);
  assert(strstr(text, kFakePsk) == NULL);
  assert(strstr(text, kFakeHexKey) == NULL);
  assert(strstr(text, "02:11:22:33:44:" "55") == NULL);
  assert(strstr(text, "00:11:22:33:44:" "55") == NULL);
}

static void test_valid_profiles_and_zero_leak_summary(void)
{
  char dir[PATH_MAX], file[PATH_MAX], err[160], summary[160];
  make_temp_dir(dir, sizeof dir);
  join_path(file, sizeof file, dir, "profile");
  const uid_t me = geteuid();
  struct piano_wifi_profile prof;

  /* 1. WPA2-PSK passphrase with CRLF endings, BSSID, and locally administered MAC. */
  char body[512];
  const int bn = snprintf(
      body, sizeof body,
      "# synthetic test comment\r\n"
      "ssid=%s\r\n"
      "security=wpa2-psk\r\n"
      "psk=%s\r\n"
      "bssid=00:11:22:33:44:" "55\r\n"
      "mac=02:11:22:33:44:" "55\r\n",
      kFakeSsid, kFakePsk);
  assert(bn > 0 && (size_t)bn < sizeof body);
  write_file_exact(file, (const uint8_t *)body, (size_t)bn, 0600);
  assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoOk);
  assert(prof.security == PianoWifiSecWpa2Psk);
  assert(prof.ssid_len == strlen(kFakeSsid));
  assert(prof.psk_len == strlen(kFakePsk));
  assert((prof.flags & (PianoWifiProfileBssid | PianoWifiProfileMac)) ==
         (PianoWifiProfileBssid | PianoWifiProfileMac));
  assert(piano_profile_io_format_summary(&prof, summary, sizeof summary) == 0);
  assert_no_secret_in(summary);
  assert_no_secret_in(err);
  assert(strstr(summary, "ssid_len=16") != NULL);
  assert(strstr(summary, "security=WPA2-PSK") != NULL);
  piano_wifi_profile_wipe(&prof);

  /* 2. Open network. */
  const int on = snprintf(body, sizeof body, "ssid=%s\nsecurity=open\n", kFakeSsid);
  assert(on > 0);
  write_file_exact(file, (const uint8_t *)body, (size_t)on, 0600);
  assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoOk);
  assert(prof.security == PianoWifiSecOpen && prof.psk_len == 0);
  piano_wifi_profile_wipe(&prof);

  /* 3. WPA2-PSK 64-hex key. */
  const int hn = snprintf(
      body, sizeof body, "ssid=%s\nsecurity=wpa2-psk\npsk=%s\n", kFakeSsid, kFakeHexKey);
  assert(hn > 0);
  write_file_exact(file, (const uint8_t *)body, (size_t)hn, 0600);
  assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoOk);
  assert(prof.psk_len == 64u);
  piano_wifi_profile_wipe(&prof);

  /* 4. WPA3-SAE. */
  const int sn = snprintf(
      body, sizeof body, "ssid=%s\nsecurity=wpa3-sae\npsk=%s\n", kFakeSsid, kFakePsk);
  assert(sn > 0);
  write_file_exact(file, (const uint8_t *)body, (size_t)sn, 0600);
  assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoOk);
  assert(prof.security == PianoWifiSecWpa3Sae);
  piano_wifi_profile_wipe(&prof);

  /* 5. Exact 4096-byte boundary with comment padding must succeed. */
  uint8_t exact[PianoWifiProfileMaxBytes];
  memset(exact, 'x', sizeof exact);
  exact[0] = '#';
  const char *tail = "\nssid=synthetic-net-01\nsecurity=open\n";
  const size_t tail_len = strlen(tail);
  memcpy(exact + sizeof exact - tail_len, tail, tail_len);
  write_file_exact(file, exact, sizeof exact, 0600);
  assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoOk);
  piano_wifi_profile_wipe(&prof);

  assert(unlink(file) == 0);
  assert(rmdir(dir) == 0);
}

static void test_symlink_owner_mode_special_and_hardlink_rejections(void)
{
  char dir[PATH_MAX], symdir[PATH_MAX], file[PATH_MAX], symfile[PATH_MAX];
  char hardlink[PATH_MAX], fifo[PATH_MAX], err[160];
  make_temp_dir(dir, sizeof dir);
  join_path(file, sizeof file, dir, "profile");
  join_path(symfile, sizeof symfile, dir, "profile-link");
  join_path(hardlink, sizeof hardlink, dir, "profile-hard");
  join_path(fifo, sizeof fifo, dir, "profile-fifo");
  const int n = snprintf(symdir, sizeof symdir, "%s-symdir", dir);
  assert(n > 0 && (size_t)n < sizeof symdir);

  const char *valid = "ssid=synthetic-net-01\nsecurity=open\n";
  write_file_exact(file, (const uint8_t *)valid, strlen(valid), 0600);
  const uid_t me = geteuid();
  struct piano_wifi_profile prof;

  /* Relative path and bad arguments. */
  assert(piano_profile_io_load_with_uid(NULL, &prof, me, err, sizeof err) == PianoProfileIoBadArg);
  assert(piano_profile_io_load_with_uid("rel/profile", &prof, me, err, sizeof err) == PianoProfileIoBadArg);
  assert(piano_profile_io_load_with_uid("/tmp/dir/", &prof, me, err, sizeof err) == PianoProfileIoBadArg);
  assert(piano_profile_io_load_with_uid("/tmp/..", &prof, me, err, sizeof err) == PianoProfileIoBadArg);

  /* Wrong owner (both parent and file). */
  assert(piano_profile_io_load_with_uid(file, &prof, me + 1u, err, sizeof err) == PianoProfileIoParentBadOwner);

  /* Symlink parent directory. */
  assert(symlink(dir, symdir) == 0);
  char through_symdir[PATH_MAX];
  join_path(through_symdir, sizeof through_symdir, symdir, "profile");
  assert(piano_profile_io_load_with_uid(through_symdir, &prof, me, err, sizeof err) == PianoProfileIoParentNotDir);
  assert(unlink(symdir) == 0);

  /* Parent directory bad modes. */
  const mode_t bad_dir_modes[] = { 0720, 0702, 0750, 0755, 0777, 01700 };
  for (size_t i = 0; i < sizeof bad_dir_modes / sizeof bad_dir_modes[0]; ++i) {
    assert(chmod(dir, bad_dir_modes[i]) == 0);
    assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoParentBadMode);
  }
  assert(chmod(dir, 0700) == 0);

  /* Symlink file. */
  assert(symlink(file, symfile) == 0);
  assert(piano_profile_io_load_with_uid(symfile, &prof, me, err, sizeof err) == PianoProfileIoIsSymlink);
  assert(unlink(symfile) == 0);

  /* Non-regular file (FIFO must not block thanks to O_NONBLOCK). */
  assert(mkfifo(fifo, 0600) == 0);
  assert(piano_profile_io_load_with_uid(fifo, &prof, me, err, sizeof err) == PianoProfileIoNotRegular);
  assert(unlink(fifo) == 0);

  /* Subdirectory as file target. */
  assert(mkdir(fifo, 0600) == 0);
  assert(piano_profile_io_load_with_uid(fifo, &prof, me, err, sizeof err) == PianoProfileIoNotRegular);
  assert(rmdir(fifo) == 0);

  /* Bad file modes (group/other read/write, exec, read-only, setuid). */
  const mode_t bad_file_modes[] = { 0620, 0602, 0640, 0604, 0660, 0666, 0700, 0400, 04600 };
  for (size_t i = 0; i < sizeof bad_file_modes / sizeof bad_file_modes[0]; ++i) {
    assert(chmod(file, bad_file_modes[i]) == 0);
    assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoFileBadMode);
  }
  assert(chmod(file, 0600) == 0);

  /* Hardlink refused. */
  assert(link(file, hardlink) == 0);
  assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoHardlink);
  assert(unlink(hardlink) == 0);

  /* Default root-only helper rejects unprivileged file (when running non-root). */
  if (me != 0) {
    assert(piano_profile_io_load_default(file, &prof, err, sizeof err) == PianoProfileIoParentBadOwner);
  }

  assert(unlink(file) == 0);
  assert(rmdir(dir) == 0);
}

static void test_size_newline_control_chars_and_parse_errors(void)
{
  char dir[PATH_MAX], file[PATH_MAX], err[160];
  make_temp_dir(dir, sizeof dir);
  join_path(file, sizeof file, dir, "profile");
  const uid_t me = geteuid();
  struct piano_wifi_profile prof;

  /* Empty file. */
  write_file_exact(file, (const uint8_t *)"", 0, 0600);
  assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoEmpty);

  /* Oversized file (4097 bytes). */
  uint8_t big[PianoWifiProfileMaxBytes + 1u];
  memset(big, 'a', sizeof big);
  big[0] = '#';
  big[sizeof big - 1u] = '\n';
  write_file_exact(file, big, sizeof big, 0600);
  assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoTooLarge);

  /* Missing trailing newline. */
  const char *no_nl = "ssid=synthetic-net-01\nsecurity=open";
  write_file_exact(file, (const uint8_t *)no_nl, strlen(no_nl), 0600);
  assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoNoTrailingNewline);

  /* Embedded control characters (NUL, BEL, TAB, CR without LF, double CR, DEL). */
  const char ctrl_nul[] = "ssid=synthetic-net-01\0bad\nsecurity=open\n";
  write_file_exact(file, (const uint8_t *)ctrl_nul, sizeof ctrl_nul - 1u, 0600);
  assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoControlChar);

  const char *bad_samples[] = {
    "ssid=synthetic\x07net\nsecurity=open\n",
    "ssid=synthetic\tnet\nsecurity=open\n",
    "ssid=synthetic\rnet\nsecurity=open\n",
    "ssid=synthetic-net-01\r\r\nsecurity=open\n",
    "ssid=synthetic\x7fnet\nsecurity=open\n",
    "# comment\x1bwith-esc\nssid=synthetic-net-01\nsecurity=open\n",
    "ssid=synthetic-net-01\nsecurity=wpa2-psk\npsk=fake-passphrase\x0b-test\n",
  };
  for (size_t i = 0; i < sizeof bad_samples / sizeof bad_samples[0]; ++i) {
    write_file_exact(file, (const uint8_t *)bad_samples[i], strlen(bad_samples[i]), 0600);
    assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoControlChar);
    assert_no_secret_in(err);
  }

  /* Semantic parse errors must wipe output and leak no plaintext. */
  const char *parse_bad[] = {
    "ssid=synthetic-net-01\nsecurity=open\npsk=fake-passphrase-for-host-test\n",
    "ssid=synthetic-net-01\nsecurity=wpa2-psk\npsk=short\n",
    "ssid=synthetic-net-01\nsecurity=open\nunknown=fake-passphrase-for-host-test\n",
    "ssid=synthetic-net-01\nsecurity=open\nbssid=01:11:22:33:44:" "55\n",
    "ssid=synthetic-net-01\nsecurity=open\nmac=00:11:22:33:44:" "55\n",
  };
  for (size_t i = 0; i < sizeof parse_bad / sizeof parse_bad[0]; ++i) {
    write_file_exact(file, (const uint8_t *)parse_bad[i], strlen(parse_bad[i]), 0600);
    assert(piano_profile_io_load_with_uid(file, &prof, me, err, sizeof err) == PianoProfileIoParseError);
    assert(prof.ssid_len == 0 && prof.psk_len == 0);
    assert_no_secret_in(err);
  }

  assert(unlink(file) == 0);
  assert(rmdir(dir) == 0);
}

static void test_boot_marker_validation(void)
{
  char dir[PATH_MAX], marker[PATH_MAX], link_marker[PATH_MAX], err[160];
  make_temp_dir(dir, sizeof dir);
  join_path(marker, sizeof marker, dir, "marker");
  join_path(link_marker, sizeof link_marker, dir, "marker-link");
  const uid_t me = geteuid();

  assert(piano_boot_uuid_is_valid(kSyntheticUuid) == 1);
  assert(piano_boot_uuid_is_valid("not-a-uuid") == 0);
  assert(piano_boot_uuid_is_valid("11111111-2222-3333-4444-55555555555g") == 0);

  char line[64];
  const int n = snprintf(line, sizeof line, "%s\n", kSyntheticUuid);
  assert(n == 37);
  write_file_exact(marker, (const uint8_t *)line, (size_t)n, 0600);
  assert(piano_boot_marker_matches_with_uid(marker, kSyntheticUuid, me, err, sizeof err) == PianoProfileIoOk);
  assert(piano_boot_marker_matches_with_uid(marker, kOtherUuid, me, err, sizeof err) == PianoProfileIoMarkerMismatch);

  /* Without trailing newline also accepted. */
  write_file_exact(marker, (const uint8_t *)kSyntheticUuid, 36u, 0600);
  assert(piano_boot_marker_matches_with_uid(marker, kSyntheticUuid, me, err, sizeof err) == PianoProfileIoOk);

  /* Bad mode and symlink refused. */
  assert(chmod(marker, 0644) == 0);
  assert(piano_boot_marker_matches_with_uid(marker, kSyntheticUuid, me, err, sizeof err) == PianoProfileIoFileBadMode);
  assert(chmod(marker, 0600) == 0);
  assert(symlink(marker, link_marker) == 0);
  assert(piano_boot_marker_matches_with_uid(link_marker, kSyntheticUuid, me, err, sizeof err) == PianoProfileIoIsSymlink);
  assert(unlink(link_marker) == 0);

  assert(unlink(marker) == 0);
  assert(rmdir(dir) == 0);
}

struct mock_cli_ctx {
  int ready_ret;
  int assoc_ret;
  uint32_t receipt_seq[8];
  unsigned receipt_len;
  unsigned receipt_idx;
  unsigned ready_calls;
  unsigned assoc_calls;
};

static int mock_ready(void *p)
{
  struct mock_cli_ctx *c = (struct mock_cli_ctx *)p;
  ++c->ready_calls;
  return c->ready_ret;
}

static uint32_t mock_receipt(void *p)
{
  struct mock_cli_ctx *c = (struct mock_cli_ctx *)p;
  const unsigned idx = c->receipt_idx < c->receipt_len ? c->receipt_idx : c->receipt_len - 1u;
  ++c->receipt_idx;
  return c->receipt_seq[idx];
}

static int mock_assoc(void *p)
{
  struct mock_cli_ctx *c = (struct mock_cli_ctx *)p;
  ++c->assoc_calls;
  return c->assoc_ret;
}

static void mock_pause(void *p)
{
  (void)p;
}

static void test_join_cli_contract_with_injected_transport(void)
{
  char dir[PATH_MAX], file[PATH_MAX], marker[PATH_MAX], log_buf[2048];
  make_temp_dir(dir, sizeof dir);
  join_path(file, sizeof file, dir, "profile");
  join_path(marker, sizeof marker, dir, "marker");
  const uid_t me = geteuid();

  char body[256];
  const int bn = snprintf(
      body, sizeof body, "ssid=%s\nsecurity=wpa2-psk\npsk=%s\n", kFakeSsid, kFakePsk);
  assert(bn > 0);
  write_file_exact(file, (const uint8_t *)body, (size_t)bn, 0600);
  write_file_exact(marker, (const uint8_t *)kSyntheticUuid, 36u, 0600);

  /* 1. Marker mismatch skips profile load and transport. */
  {
    FILE *logf = tmpfile();
    assert(logf != NULL);
    struct mock_cli_ctx ctx = { .ready_ret = 1, .assoc_ret = 1, .receipt_seq = { 1, 2 }, .receipt_len = 2 };
    struct piano_boot_join_transport tr = { &ctx, mock_ready, mock_receipt, mock_assoc, mock_pause };
    struct piano_join_cli_options opts = {
      .profile_path = file, .marker_path = marker, .expected_boot_uuid = kOtherUuid,
      .required_uid = me, .ready_limit = 2, .dry_run = 0, .log_stream = logf
    };
    struct piano_join_cli_result res;
    assert(piano_join_run(&opts, &tr, &res) == 1);
    assert(res.profile_status == PianoProfileIoMarkerMismatch);
    assert(res.attempted_associate == 0 && ctx.ready_calls == 0 && ctx.assoc_calls == 0);
    read_tmpfile(logf, log_buf, sizeof log_buf);
    assert_no_secret_in(log_buf);
    fclose(logf);
  }

  /* 2. Dry-run validates profile, logs metadata-only summary, skips transport. */
  {
    FILE *logf = tmpfile();
    assert(logf != NULL);
    struct piano_join_cli_options opts = {
      .profile_path = file, .marker_path = marker, .expected_boot_uuid = kSyntheticUuid,
      .required_uid = me, .ready_limit = 2, .dry_run = 1, .log_stream = logf
    };
    struct piano_join_cli_result res;
    assert(piano_join_run(&opts, NULL, &res) == 0);
    assert(res.profile_status == PianoProfileIoOk);
    assert(res.attempted_associate == 0 && res.ssid_len == strlen(kFakeSsid) && res.psk_given == 1);
    read_tmpfile(logf, log_buf, sizeof log_buf);
    assert(strstr(log_buf, "dry-run complete") != NULL);
    assert_no_secret_in(log_buf);
    fclose(logf);
  }

  /* 3. Successful single-attempt join with fresh SET20 receipt. */
  {
    FILE *logf = tmpfile();
    assert(logf != NULL);
    struct mock_cli_ctx ctx = { .ready_ret = 1, .assoc_ret = 1, .receipt_seq = { 10, 11 }, .receipt_len = 2 };
    struct piano_boot_join_transport tr = { &ctx, mock_ready, mock_receipt, mock_assoc, mock_pause };
    struct piano_join_cli_options opts = {
      .profile_path = file, .marker_path = marker, .expected_boot_uuid = kSyntheticUuid,
      .required_uid = me, .ready_limit = 3, .dry_run = 0, .log_stream = logf
    };
    struct piano_join_cli_result res;
    assert(piano_join_run(&opts, &tr, &res) == 0);
    assert(res.boot_join_status == PianoBootJoinOk);
    assert(res.attempted_associate == 1 && ctx.assoc_calls == 1);
    read_tmpfile(logf, log_buf, sizeof log_buf);
    assert_no_secret_in(log_buf);
    fclose(logf);
  }

  /* 4. Missing new SET20 returns 10 + 3 with single associate() call. */
  {
    FILE *logf = tmpfile();
    assert(logf != NULL);
    struct mock_cli_ctx ctx = { .ready_ret = 1, .assoc_ret = 1, .receipt_seq = { 10 }, .receipt_len = 1 };
    struct piano_boot_join_transport tr = { &ctx, mock_ready, mock_receipt, mock_assoc, mock_pause };
    struct piano_join_cli_options opts = {
      .profile_path = file, .marker_path = NULL, .expected_boot_uuid = NULL,
      .required_uid = me, .ready_limit = 2, .dry_run = 0, .log_stream = logf
    };
    struct piano_join_cli_result res;
    assert(piano_join_run(&opts, &tr, &res) == 10 + PianoBootJoinNoSet20Receipt);
    assert(res.boot_join_status == PianoBootJoinNoSet20Receipt);
    assert(res.attempted_associate == 1 && ctx.assoc_calls == 1);
    read_tmpfile(logf, log_buf, sizeof log_buf);
    assert_no_secret_in(log_buf);
    fclose(logf);
  }

  /* 5. Readiness timeout never calls associate(). */
  {
    FILE *logf = tmpfile();
    assert(logf != NULL);
    struct mock_cli_ctx ctx = { .ready_ret = 0, .assoc_ret = 1, .receipt_seq = { 10 }, .receipt_len = 1 };
    struct piano_boot_join_transport tr = { &ctx, mock_ready, mock_receipt, mock_assoc, mock_pause };
    struct piano_join_cli_options opts = {
      .profile_path = file, .marker_path = NULL, .expected_boot_uuid = NULL,
      .required_uid = me, .ready_limit = 2, .dry_run = 0, .log_stream = logf
    };
    struct piano_join_cli_result res;
    assert(piano_join_run(&opts, &tr, &res) == 10 + PianoBootJoinReadinessTimeout);
    assert(res.attempted_associate == 0 && ctx.assoc_calls == 0);
    read_tmpfile(logf, log_buf, sizeof log_buf);
    assert_no_secret_in(log_buf);
    fclose(logf);
  }

  assert(unlink(marker) == 0);
  assert(unlink(file) == 0);
  assert(rmdir(dir) == 0);
}

int main(void)
{
  test_valid_profiles_and_zero_leak_summary();
  test_symlink_owner_mode_special_and_hardlink_rejections();
  test_size_newline_control_chars_and_parse_errors();
  test_boot_marker_validation();
  test_join_cli_contract_with_injected_transport();
  puts("test_profile_io_and_cli_host: all checks passed");
  return 0;
}
