# PMIC die telemetry read-only investigation

The local live FDT labels ADC channels pmk8550_die_temp, pm8550vs_c_die_temp, pm8550ve_die_temp, pmxr2230_die_temp, and pm7550ba_die_temp. Labels and channel nodes do not establish a macOS-safe provider, conversion formula, update cadence, or tenth-degree unit. BATTMGR currently publishes battery Temperature in hundredths of a degree only. Do not probe SPMI registers or enable new ADC accesses.

From Android before the RAM boot, collect the kernel published thermal-zone types and values. This reads existing sysfs files.

```sh
adb shell 'for z in /sys/class/thermal/thermal_zone*; do
  [ -r "$z/type" ] || continue
  t=$(cat "$z/type")
  case "$t" in *pmk8550*|*pm8550*|*pmxr2230*|*pm7550*|*pmic*|*PMIC*)
    printf "%s " "$z"; cat "$z/type"; cat "$z/temp" 2>/dev/null || true
    for f in "$z"/trip_point_*_type "$z"/trip_point_*_temp; do
      [ -r "$f" ] && printf "%s=" "${f##*/}" && cat "$f"
    done ;;
  esac
done'
```

Also record kernel/Android build identity and repeat readings at idle and under ordinary display load. Do not heat the tablet. A candidate is usable only after matching the zone provider path to an identified PMIC ADC channel, verifying the driver scale and sign conversion, and establishing stability in both states. Correlate with battery/charger values only to reject confusion between sources. Once verified, implement PmicDieDeciC, then host-test conversion, invalid sentinel, and source selection. Until then PmicTempValid must remain false.
