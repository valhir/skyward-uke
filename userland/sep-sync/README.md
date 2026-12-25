<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `userland/sep-sync`

OpenDirectory `SALTED-SHA512-PBKDF2` verifier sync tool and LaunchDaemon for `MinimalAppleSEP` (`sep=3`) on Xiaomi Pad 7 Pro (`muyu` / SM8635).

- **Upstream attribution**: Adapted from `TongHuaQWQ/macOS-ForUke` (`tools/sep/uke_sep_tool.c`, `com.uke.sep-sync.plist`, `BSD-2-Clause-Patent`) pairing with `TongHuaQWQ/MinimalAppleSEP` (`2662e83`) and `TongHuaQWQ/MinimalAppleACM` (`4869843`).
- **Behavior**: Reads the active local user's (`uid >= 500`) OpenDirectory `ShadowHashData` (`SALTED-SHA512-PBKDF2` salt, iteration count, and 64-byte hash — never plaintext passwords) and pushes it to `MinimalAppleSEPUserClient` selector `7` (`kMinimalSepSelSetPbkdf2Verifier`). Re-syncs automatically via `WatchPaths` whenever `/var/db/dslocal/nodes/Default/users` changes.
- **Security boundary**: Local software/platform-bound verifier only; does not claim Apple factory SEP UID/GID keys or BAA certs.
