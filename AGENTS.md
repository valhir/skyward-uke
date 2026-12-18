# Project safety rules

This repository is an offline research and bring-up workspace.

- Never compile C, C++, kernel, driver, or Metal code in an offline audit.
- Never use a device, adb, fastboot, block device, vendor firmware, or Apple binaries.
- Never relock the bootloader or flash or modify protected stock partitions.
- Default operation is limited to a temporary pure-RAM boot.
- Do not raise evidence levels in porting.toml, edit existing patch contents,
  rename driver source files, or change the default 4K build behavior.
- Hardware gaps for SM8635 must say 待对照 muyu 实时 FDT/厂商模块核实.
- Do not run git add or git commit from an automated audit.

