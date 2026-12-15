# SPDX-License-Identifier: GPL-2.0-or-later

import subprocess
import sys
import tempfile
from pathlib import Path


qemu, firmware, application = sys.argv[1:]
with tempfile.TemporaryDirectory() as directory:
    disk = Path(directory) / 'efi.img'
    with disk.open('wb') as file:
        file.truncate(32 * 1024 * 1024)
    subprocess.run(['mformat', '-i', disk, '::'], check=True)
    subprocess.run(['mmd', '-i', disk, '::/EFI', '::/EFI/BOOT'], check=True)
    subprocess.run(['mcopy', '-i', disk, application, '::/EFI/BOOT/BOOTIA64.EFI'], check=True)

    command = [
        qemu,
        '-M',
        'ia64-vpc,firmware-console=serial,nvram=none',
        '-m',
        '512M',
        '-bios',
        firmware,
        '-monitor',
        'none',
        '-display',
        'none',
        '-serial',
        'stdio',
        '-net',
        'none',
        '-drive',
        f'file={disk},format=raw,snapshot=on',
    ]
    with subprocess.Popen(command, stdout=subprocess.PIPE) as vm:
        try:
            passed = False
            for line in vm.stdout:
                print(line.decode(errors='replace').rstrip())
                if b'IA64 PE ABI PASS' in line:
                    passed = True
                if b'StartImage returned status=' in line:
                    if not passed or not line.rstrip().endswith(b'=0x0000000000000000'):
                        raise SystemExit('IA-64 image execution failed')
                    break
            else:
                raise SystemExit('QEMU exited before the image returned')
        finally:
            vm.terminate()
