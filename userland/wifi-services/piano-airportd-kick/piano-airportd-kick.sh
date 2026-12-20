#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Status: OFFLINE DRAFT — NOT wired into image/ or trustcache; NOT verified on hardware.
#
# Normal launchd/IOKit discovery gets the first opportunity to adopt
# PianoWifi80211. Only start a missing airportd or restart one that failed to
# adopt the interface; then kickstart org.muyu.piano-wifi-join (without -k) so
# it can never interrupt an already-running helper.
#
# Install (only after live verification and trustcache/image integration):
#   /usr/local/libexec/piano-airportd-kick               (root:wheel 0755)
#   /Library/LaunchDaemons/org.muyu.piano-airportd-kick.plist (root:wheel 0644)

set -u
umask 077

say() {
  /usr/bin/logger -t piano-airportd-kick "$*"
  echo "piano-airportd-kick: $(/bin/date +%T) $*" > /dev/console 2> /dev/null || true
  echo "piano-airportd-kick: $(/bin/date +%T) $*"
}

if [ "$(/usr/bin/id -u)" -ne 0 ]; then
  echo "piano-airportd-kick: must run as root" >&2
  exit 1
fi

# k27 patch 0076 exposes the full merged line (including ADT tail) via
# kern.piano_bootargs; fall back to kern.bootargs on kernels without it.
bootargs=$(/usr/sbin/sysctl -n kern.piano_bootargs 2> /dev/null) ||
  bootargs=$(/usr/sbin/sysctl -n kern.bootargs 2> /dev/null) || exit 1
case " $bootargs " in
  *" piano-wifi-native-boot=1 "*) ;;
  *) exit 0 ;;
esac

boot=$(/usr/sbin/sysctl -n kern.bootsessionuuid 2> /dev/null) || exit 1
case "$boot" in
  ????????-????-????-????-????????????) ;;
  *) exit 1 ;;
esac
case "$boot" in
  *[!0-9a-fA-F-]*) exit 1 ;;
esac

marker=/var/run/piano-airportd-kick
if [ -L "$marker" ]; then
  say "refusing symlink marker at $marker"
  exit 1
fi
if [ -f "$marker" ] && [ "$(/bin/cat "$marker" 2> /dev/null)" = "$boot" ]; then
  exit 0
fi

# Wait for PianoWifi80211 to answer apple80211 requests and publish a BSD name.
# PianoWifi80211.h sets piano-wifi-apple80211-answering = fIfName on the
# controller and the interface child carries "BSD Name".
bsd=""
i=0
while [ "$i" -lt 600 ]; do
  tree=$(/usr/sbin/ioreg -l -r -c PianoWifi80211 -d 2 2> /dev/null)
  if printf '%s\n' "$tree" | /usr/bin/grep -q '"piano-wifi-apple80211-answering"'; then
    bsd=$(printf '%s\n' "$tree" | /usr/bin/sed -n 's/.*"BSD Name" = "\(en[0-9][0-9]*\)".*/\1/p' | /usr/bin/head -n 1)
    if [ -z "$bsd" ]; then
      bsd=$(printf '%s\n' "$tree" | /usr/bin/sed -n 's/.*"piano-wifi-apple80211-answering" = "\(en[0-9][0-9]*\)".*/\1/p' | /usr/bin/head -n 1)
    fi
    [ -n "$bsd" ] && break
  fi
  sleep 1
  i=$((i + 1))
done
[ -n "$bsd" ] || exit 0

case "$(/usr/sbin/sysctl -n machdep.piano_wifi_apple80211 2> /dev/null)" in
  [1-9]*) ;;
  *) exit 0 ;;
esac
[ "$(/usr/sbin/sysctl -n machdep.piano_wifi_native_boot 2> /dev/null)" = 1 ] || exit 0

airportd_pid() {
  /bin/launchctl print system/com.apple.airportd 2> /dev/null |
    /usr/bin/awk '$1 == "pid" && $2 == "=" && $3 ~ /^[1-9][0-9]*$/ { print $3; exit }'
}

adopted_pid=""
wait_for_adoption() {
  n=0
  while [ "$n" -lt "$1" ]; do
    pid=$(airportd_pid)
    adopted=$(/usr/sbin/ioreg -l -r -c PianoWifi80211 -d 1 2> /dev/null |
      /usr/bin/awk '$1 == "\"piano-wifi-airportd-adopted\"" && $2 == "=" { print $3; exit }')
    if [ -n "$pid" ] && [ "$pid" = "$adopted" ]; then
      adopted_pid="$pid"
      return 0
    fi
    sleep 1
    n=$((n + 1))
  done
  return 1
}

say "PianoWifi80211 answers and its interface is $bsd (after ${i} s)"
mode=observed
if ! wait_for_adoption 10; then
  pid=$(airportd_pid)
  if [ -n "$pid" ]; then
    mode=restarted
    say "PianoWifiAirportdKickV1 restart-needed pid=$pid"
    /bin/launchctl kickstart -k system/com.apple.airportd > /dev/null 2>&1 || exit 1
  else
    mode=started
    say "PianoWifiAirportdKickV1 start-needed"
    /bin/launchctl kickstart system/com.apple.airportd > /dev/null 2>&1 || exit 1
  fi
  if ! wait_for_adoption 30; then
    say "PianoWifiAirportdKickV1 adoption-timeout mode=$mode"
    exit 1
  fi
fi

# Atomic root-only marker (mode 0600 via umask 077) records this boot UUID.
receipt=$(/usr/bin/mktemp /var/run/piano-airportd-kick.XXXXXXXX) || exit 1
if ! printf '%s\n' "$boot" > "$receipt" || ! /bin/mv -f "$receipt" "$marker"; then
  /bin/rm -f "$receipt"
  exit 1
fi
say "PianoWifiAirportdKickV1 complete mode=$mode pid=$adopted_pid"

# On first provisioning, the staged job may still be getting registered.
# kickstart without -k will never interrupt an already-running helper.
i=0
while [ "$i" -lt 30 ]; do
  if /bin/launchctl kickstart system/org.muyu.piano-wifi-join > /dev/null 2>&1; then
    say "PianoWifiAirportdKickV1 helper=started"
    exit 0
  fi
  sleep 1
  i=$((i + 1))
done
say "PianoWifiAirportdKickV1 helper=unavailable"
exit 1
