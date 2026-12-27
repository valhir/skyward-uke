#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
import json
from pathlib import Path
import tempfile

def main():
    with tempfile.TemporaryDirectory() as d:
        p = Path(d) / 'report.json'
        sample = {'mode':'ram','data_persist':0,'piano_nvram_log':0,'esp_mounted':False,'reboot_count':0}
        p.write_text(json.dumps(sample))
        got = json.loads(p.read_text())
        assert got['mode'] == 'ram' and got['data_persist'] == 0
        assert got['piano_nvram_log'] == 0 and not got['esp_mounted'] and got['reboot_count'] == 0
    print('RAM regression schema self-test passed')
if __name__ == '__main__': main()
