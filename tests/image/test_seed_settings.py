# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Unit tests for image/seed_settings.py disabled-jobs policy and static wallpaper."""
from pathlib import Path
import plistlib
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'image'))
import seed_settings as seed


class SeedSettingsTest(unittest.TestCase):
    def test_disabled_jobs_policy(self):
        # Spotlight (campo) and Applications must NOT be disabled.
        self.assertNotIn('com.apple.campo', seed.DESKTOP_DISABLED)
        self.assertNotIn('com.apple.campo', seed.USER_DISABLED)
        # Unnecessary msrpc entries removed in erhai 0.14.0.
        for job in seed.DESKTOP_DISABLED:
            self.assertFalse(job.startswith('com.apple.msrpc.'), job)
        # Core harmful daemons stay disabled (AppSSODaemon SIGABRTs on macOS 27.3 and deadlocks Safari/CFNetwork).
        for required in (
            'com.apple.watchdogd',
            'com.apple.mobileactivationd',
            'com.apple.prngseedd',
            'com.apple.security.xprotectd',
            'com.apple.endpointsecurity.endpointsecurityd',
            'com.apple.modelcatalogd',
            'com.apple.AppSSODaemon',
        ):
            self.assertIn(required, seed.DESKTOP_DISABLED)
        # Per-user Apple Intelligence model downloader stays disabled.
        self.assertIn('com.apple.ModelCatalogAgent', seed.USER_DISABLED)

    def test_static_wallpaper_and_user_overrides(self):
        out = {
            path: data
            for path, data, *_ in seed.files(
                {'user': 'muyu', 'password': 'secret', 'auto_login': True},
                {},
            )
        }
        # System overrides include modelcatalogd and exclude campo.
        sys_disabled = plistlib.loads(out[seed.DISABLED])
        self.assertTrue(sys_disabled['com.apple.modelcatalogd'])
        self.assertNotIn('com.apple.campo', sys_disabled)

        # User overrides disable ModelCatalogAgent only.
        user_disabled_path = f'{seed.DISABLED_DIR}/disabled.501.plist'
        self.assertIn(user_disabled_path, out)
        user_disabled = plistlib.loads(out[user_disabled_path])
        self.assertTrue(user_disabled['com.apple.ModelCatalogAgent'])
        self.assertNotIn('com.apple.campo', user_disabled)

        # Static Mac Blue wallpaper index written to both template and user home.
        for wp_path in (
            f'{seed.TEMPLATE}/Non_localized/{seed.WALLPAPER_INDEX}',
            f'Users/muyu/{seed.WALLPAPER_INDEX}',
        ):
            self.assertIn(wp_path, out)
            idx = plistlib.loads(out[wp_path])
            choice = idx['AllSpacesAndDisplays']['Desktop']['Content']['Choices'][0]
            self.assertEqual(choice['Provider'], 'com.apple.wallpaper.choice.image')
            self.assertEqual(choice['Files'][0]['relative'], seed.WALLPAPER)
            cfg = plistlib.loads(choice['Configuration'])
            self.assertEqual(cfg['type'], 'imageFile')
            self.assertEqual(cfg['url']['relative'], seed.WALLPAPER)


if __name__ == '__main__':
    unittest.main()
