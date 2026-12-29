#!/usr/bin/env python3
# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Boot an installation ISO headless in QEMU with a shared drive, a serial log and a QMP socket
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
import argparse, os, shlex, shutil, subprocess, sys, time

p = argparse.ArgumentParser()
p.add_argument('dir', help='state directory: vars.fd, serial.log, qemu.log, qmp, pid')
p.add_argument('iso')
p.add_argument('share', help='a folder (vvfat) or a .img made by fatimg.py')
p.add_argument('--seconds', type=int, default=3000, help='the VM is stopped after this long')
p.add_argument('--accel', choices=('kvm', 'tcg'), default='kvm')
p.add_argument('--vga', default='-vga std', help='QEMU display options')
p.add_argument('--extra', default='', help='more QEMU options, such as audio or -gdb')
p.add_argument('--ovmf', default='/usr/share/OVMF')
a = p.parse_args()

os.makedirs(a.dir, exist_ok=True)
at = lambda name: os.path.join(a.dir, name)
shutil.copy(a.ovmf + '/OVMF_VARS_4M.fd', at('vars.fd'))
share = 'file=' + a.share if a.share.endswith('.img') else 'file=fat:rw:16:' + a.share
cmd = ['qemu-system-x86_64', '-machine', 'q35,accel=' + a.accel, '-cpu', 'host' if a.accel == 'kvm' else 'max',
       '-smp', '4', '-m', '3072',
       '-drive', 'if=pflash,format=raw,readonly=on,file=' + a.ovmf + '/OVMF_CODE_4M.fd',
       '-drive', 'if=pflash,format=raw,file=' + at('vars.fd'),
       # USB storage: with KVM, AHCI disks time out on LiberNT every ten seconds
       '-device', 'qemu-xhci,id=x',
       '-drive', 'if=none,id=u,format=raw,readonly=on,file=' + a.iso, '-device', 'usb-storage,bus=x.0,drive=u,bootindex=0',
       '-drive', share + ',format=raw,if=none,id=f', '-device', 'usb-storage,bus=x.0,drive=f',
       *shlex.split(a.vga), '-display', 'none', '-nic', 'none', *shlex.split(a.extra),
       '-serial', 'file:' + at('serial.log'), '-qmp', 'unix:' + at('qmp') + ',server,nowait', '-no-reboot']
with open(at('qemu.log'), 'w') as log:
    vm = subprocess.Popen(cmd, stdout=log, stderr=log)
with open(at('pid'), 'w') as f:
    f.write(str(vm.pid))
try:
    code = vm.wait(a.seconds)
    print('qemu exited', code, open(at('qemu.log')).read())
    sys.exit(1 if code else 0)
except subprocess.TimeoutExpired:
    vm.terminate()
    print('stopped after', a.seconds, 'seconds')
