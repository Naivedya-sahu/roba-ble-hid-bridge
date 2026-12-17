"""Compile and exercise the real USB leaf; no Zephyr installation required."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]

def main():
    source = ROOT / 'firmware/m1-hogp/src/bridge_usb.c'
    assert source.is_file(), 'USB leaf implementation missing'
    cc = os.environ.get('CC') or shutil.which('gcc') or 'C:/DevCache/mingw64/bin/gcc.exe'
    scratch = os.environ.get('TMPDIR')
    if not scratch and os.name == 'nt':
        scratch = str(Path(os.environ['LOCALAPPDATA']) / 'hermes/profiles/work/cache/scratch')
    with tempfile.TemporaryDirectory(prefix='usb-native-', dir=scratch) as tmp:
        exe = Path(tmp) / 'usb-native.exe'
        subprocess.run([cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic',
                        '-static', '-pthread', '-I', str(ROOT / 'tests/usb/stubs'),
                        str(ROOT / 'tests/usb/native.c'), '-o', str(exe)], check=True, timeout=60)
        for _ in range(5):
            subprocess.run([str(exe)], check=True, timeout=30)
    print('USB_NATIVE_PASS')

if __name__ == '__main__':
    main()
