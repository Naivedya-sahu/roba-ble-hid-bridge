"""Native policy check plus structural checks; not a Bluetooth hardware simulation."""
from pathlib import Path
import os
import subprocess
ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
cc = 'C:/DevCache/mingw64/bin/gcc.exe' if os.name == 'nt' else 'gcc'
out = HERE / ('test_policy.exe' if os.name == 'nt' else 'test_policy')
subprocess.run([cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-static',
                str(HERE / 'test_policy.c'), '-o', str(out)], check=True)
subprocess.run([str(out)], check=True)
source = (ROOT / 'firmware/m1-hogp/src/main.c').read_text()
config = (ROOT / 'firmware/m1-hogp/prj.conf').read_text()
def check(s):
    for token in ['bt_conn_set_security(conn, BT_SECURITY_L4)', 'authenticated_bond(conn)',
                  'bt_hogp_handles_assign(dm, &hogp)', 'bt_hogp_rep_subscribe(&hogp, rep, hogp_notify_cb)',
                  'bt_gatt_dm_start(conn, NULL, &discovery_callbacks, NULL)',
                  '.passkey_display = passkey_display', 'if (err) fail(2);']:
        assert token in s, token
    for forbidden in ['bt_unpair(', 'settings_delete(', 'patch_broken_uuids(', 'BT_SECURITY_L2',
                      'roba_hid_report_desc', 'g_map_loaded', 'MAP_SETTINGS_PATH']:
        assert forbidden not in s, forbidden
check(source)
try:
    check(source.replace('BT_SECURITY_L4', 'BT_SECURITY_L2'))
except AssertionError:
    pass
else:
    raise AssertionError('weak security negative control passed')
for item in ['CONFIG_BT_SMP_SC_ONLY=y', 'CONFIG_BT_BONDING_REQUIRED=y',
             'CONFIG_USB_HID_BOOT_PROTOCOL=y', 'CONFIG_USB_HID_DEVICE_COUNT=2',
             'CONFIG_USB_DEVICE_INITIALIZE_AT_BOOT=n', 'CONFIG_BUILD_OUTPUT_UF2=y']:
    assert item in config, item
print('BRIDGE_PARENT_PASS')
