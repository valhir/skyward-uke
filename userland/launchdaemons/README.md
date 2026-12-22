<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `userland/launchdaemons`

Optional system `LaunchDaemon` plists for Xiaomi Pad 7 Pro (`muyu` / SM8635) on macOS 27.

## `org.unixnu.spotlight-off.plist`

- **Upstream attribution**: Directly ported from `UniXNU/UniXNU` PR #418 (commit `f56bff4ef69be6b6797481cba7c0dd9379ae4bee`).
- **Behavior**: Runs once at boot (`RunAtLoad=true`, no `KeepAlive`) and disables Spotlight indexing across mounted volumes via `/usr/bin/mdutil -a -i off` (up to 5 attempts with 2 s retry) **unless** the opt-in sentinel file `/private/var/db/.unixnu-spotlight-enable` exists.
- **Why**: Avoids background `mds`/`mds_stores` CPU and UFS I/O churn during daily tablet use and power/sleep measurements.

### Install

```sh
sudo install -o root -g wheel -m 0644 \
  userland/launchdaemons/org.unixnu.spotlight-off.plist \
  /Library/LaunchDaemons/org.unixnu.spotlight-off.plist
sudo launchctl bootstrap system /Library/LaunchDaemons/org.unixnu.spotlight-off.plist
```

### Opt In / Restore Spotlight

```sh
sudo touch /private/var/db/.unixnu-spotlight-enable
sudo mdutil -a -i on
```

To remove the daemon entirely:

```sh
sudo launchctl bootout system/org.unixnu.spotlight-off
sudo rm -f /Library/LaunchDaemons/org.unixnu.spotlight-off.plist
sudo mdutil -a -i on
```
