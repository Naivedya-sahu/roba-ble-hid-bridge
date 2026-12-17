"""Validate real CI output: one UF2, XIAO application bounds and resolved config."""
from pathlib import Path
import hashlib
import json
import struct
import sys
out = Path(sys.argv[1])
file = out / 'roba_xiao_btremote.uf2'
assert list(out.glob('*.uf2')) == [file], 'Exactly one UF2 required'
data = file.read_bytes()
assert data and len(data) % 512 == 0
count = len(data) // 512
blocks = {}
for i in range(count):
    b = data[i*512:(i+1)*512]
    m0, m1, flags, address, size, n, total, family = struct.unpack_from('<8I', b)
    assert (m0, m1) == (0x0A324655, 0x9E5D5157)
    assert struct.unpack_from('<I', b, 508)[0] == 0x0AB16F30
    assert flags == 0x2000 and family == 0xADA52840 and size == 256
    assert total == count and n not in blocks
    assert 0x27000 <= address < address + size <= 0xEC000
    blocks[n] = (address, b[32:32+size])
assert set(blocks) == set(range(count))
assert [blocks[i][0] for i in range(count)] == list(range(0x27000, 0x27000 + count*256, 256))
payload = b''.join(blocks[i][1] for i in range(count))
sp, reset = struct.unpack_from('<II', payload)
assert 0x20000000 <= sp <= 0x20040000 and reset & 1
assert 0x27000 <= (reset & ~1) < 0x27000 + len(payload)
config = (out / 'resolved.config').read_text()
for token in ['CONFIG_USB_HID_BOOT_PROTOCOL=y', 'CONFIG_USB_HID_DEVICE_COUNT=2',
              'CONFIG_BT_SMP_SC_ONLY=y', 'CONFIG_BT_BONDING_REQUIRED=y',
              'CONFIG_BT_HOGP=y', 'CONFIG_BUILD_OUTPUT_UF2=y']:
    assert token in config, token
assert 'xiao_ble' in config and 'sense' in config.lower()
assert 'CONFIG_USB_CDC_ACM=y' not in config
partitions = (out / 'partitions.yml').read_text()
assert 'settings_storage:' in partitions and '0xec000' in partitions.lower()
sha = hashlib.sha256(data).hexdigest()
report = dict(filename=file.name, bytes=len(data), sha256=sha, blocks=count,
              start='0x27000', end_exclusive=hex(0x27000 + len(payload)),
              source_commit=(out / 'source-commit.txt').read_text().strip(),
              physical_subscription_test='pending',
              settings_range='0xec000..0xf4000 (not written by UF2)',
              bootloader_range='0xf4000..0x100000 (not written by UF2)')
(out / 'verification.json').write_text(json.dumps(report, indent=2) + '\n')
print(json.dumps(report, indent=2))
print('BRIDGE_UF2_PASS')
