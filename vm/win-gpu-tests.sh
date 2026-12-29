#!/bin/bash
# PROJECT:     LiberNT WDDM tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Run wddmgpu_test on Windows 11 with the emulated GPU, in overlays of the reference image
# COPYRIGHT:   Copyright 2026 LiberNT
#
# Usage: win-gpu-tests.sh prep                                  make the overlay with test signing (once)
#        win-gpu-tests.sh run <run name> <seconds> <test>...    results: $LDX_WORK/win.<run name>
# The reference image is only a backing file. Delete $LDX_WORK/wddmwin when finished.
set -u
VMDIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)
. "$VMDIR/env.sh"
P=$LDX_WORK/wddmwin; mkdir -p "$P"
T="$LDX_TREE/modules/rostests/wddm"; B=$LDX_OUT64/modules/rostests/wddm
W=$(mktemp -d "$LDX_WORK/wddmwin.XXXXXX"); mkdir "$W/pay"
SERVER=; GPU=; VMPID=; POKE=
trap 'kill $VMPID $SERVER $GPU $POKE 2>/dev/null; for i in 1 2 3 4 5 6 7 8 9 10; do kill -0 $VMPID 2>/dev/null || break; sleep 1; done; kill -9 $VMPID 2>/dev/null; rm -rf "$W"' EXIT
mon() { echo "$1" | socat - UNIX-CONNECT:"$W/mon" >/dev/null 2>&1; }
shot() { mon "screendump $W/s.ppm"; sleep 1; python3 -c "from PIL import Image; import sys; Image.open(sys.argv[1]).save(sys.argv[2])" "$W/s.ppm" "$1" 2>/dev/null; }
serve() { python3 -I "$VMDIR/win11/harness/server.py" "$W/pay" "$1" 8471 & SERVER=$!; }
vm() { # <disk> <vars> <extra>...
    local disk=$1 vars=$2; shift 2
    qemu-system-x86_64 -machine q35,accel=kvm,memory-backend=ram -cpu host${CPUOPT:-} -smp 4 -m 4096 \
        -object memory-backend-memfd,id=ram,size=4096M,share=on \
        -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd -drive if=pflash,format=raw,file="$vars" \
        -device ahci,id=ahci -drive id=disk,file="$disk",if=none,format=qcow2 -device ide-hd,drive=disk,bus=ahci.0 \
        -netdev user,id=n0,restrict=${RESTRICT:-off} -device e1000e,netdev=n0 \
        -display none -vnc 127.0.0.1:49 -monitor unix:"$W/mon",server,nowait -serial none -qmp unix:"$W/poke",server,nowait "$@" & VMPID=$!
    # QEMU 11.0.3 loses wake-ups of its event loop, which holds register reads of the test GPU for seconds
    sleep 1; python3 "$VMDIR/poke.py" "$W/poke" 100000 > /dev/null 2>&1 & POKE=$!
}
case $1 in
prep)
    rm -f "$P/prep.qcow2" "$P/prep.ok"; mkdir -p "$P/prep"; rm -f "$P/prep"/*
    qemu-img create -q -f qcow2 -F qcow2 -b "$LDX_WIN11/win11-base.qcow2" "$P/prep.qcow2"; cp "$LDX_WIN11/ovmf_vars.fd" "$P/vars.fd"
    cat > "$W/pay/run.cmd" <<'C'
mkdir C:\w
cd /d C:\w
curl -s -o prep.ps1 http://10.0.2.2:8471/prep.ps1
powershell -NoProfile -Command "Start-Process powershell -Verb RunAs -ArgumentList '-NoProfile -ExecutionPolicy Bypass -File C:\w\prep.ps1'"
C
    cat > "$W/pay/prep.ps1" <<'C'
Start-Transcript C:\w\prep.txt
bcdedit /set testsigning on
$g = 'HKLM:\SYSTEM\CurrentControlSet\Control\GraphicsDrivers'
New-ItemProperty $g -Name TdrDdiDelay -PropertyType DWord -Value 60 -Force
New-ItemProperty $g -Name TdrLimitCount -PropertyType DWord -Value 30 -Force
$c = New-SelfSignedCertificate -Type CodeSigningCert -Subject 'CN=LiberNT WDDM test' -CertStoreLocation Cert:\LocalMachine\My
Export-Certificate -Cert $c -FilePath C:\w\t.cer
Import-Certificate -FilePath C:\w\t.cer -CertStoreLocation Cert:\LocalMachine\Root
Import-Certificate -FilePath C:\w\t.cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher
$a = New-ScheduledTaskAction -Execute cmd.exe -Argument '/c C:\w\t\go.cmd'
$p = New-ScheduledTaskPrincipal -UserId "$env:USERDOMAIN\$env:USERNAME" -LogonType Interactive -RunLevel Highest
Register-ScheduledTask -TaskName wddm -Action $a -Principal $p -Settings (New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries)
bcdedit /enum
Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon' | Select AutoAdminLogon,AutoLogonCount
Stop-Transcript
curl.exe -s -T C:\w\prep.txt http://10.0.2.2:8471/prep.txt
shutdown /s /t 0
C
    sed -i 's/$/\r/' "$W/pay"/*; serve "$P/prep"; vm "$P/prep.qcow2" "$P/vars.fd"
    for i in $(seq 20); do
        sleep 10; kill -0 $VMPID 2>/dev/null || break
        shot "$P/prep/s$i.png"; [ $i -lt 4 ] || [ -f "$P/prep/prep.txt" ] || mon "sendkey alt-y"
    done
    kill -0 $VMPID 2>/dev/null && { echo "prep did not shut down"; exit 1; }
    [ -f "$P/prep/prep.txt" ] && touch "$P/prep.ok" && cat "$P/prep/prep.txt";;
run)
    [ -f "$P/prep.ok" ] || { echo "run prep first"; exit 1; }
    n=$2; secs=$3; shift 3; R=$LDX_WORK/win.$n; rm -rf "$R"; mkdir -p "$R"
    gcc -std=gnu11 -O2 -Wall -Wextra -Werror -o "$W/testgpu" "$T/device/testgpu.c" || exit 1
    TESTGPU_LOG=${GPULOG-1} "$W/testgpu" "$W/gpu" "$R/gpu.trace" & GPU=$!
    qemu-img create -q -f qcow2 -F qcow2 -b "$P/prep.qcow2" "$W/o.qcow2"; cp "$P/vars.fd" "$W/vars.fd"
    cp "$B/user/wddmgpu_test.exe" "$B/driver/wddmgpu.sys" "$B/umd/wddmgpu_um.dll" "$T/driver/wddmgpu.inf" "$LDX_TRUN" "$W/pay/"
    printf 'wddmgpu_test.exe %s\n' "$@" > "$W/pay/list.txt"
    cat > "$W/pay/run.cmd" <<'C'
mkdir C:\w\t
cd /d C:\w\t
for %%f in (wddmgpu_test.exe wddmgpu.sys wddmgpu_um.dll wddmgpu.inf trun.exe list.txt sign.ps1 go.cmd) do curl -s -o %%f http://10.0.2.2:8471/%%f
schtasks /run /tn wddm
C
    cat > "$W/pay/sign.ps1" <<'C'
$c = Get-ChildItem Cert:\LocalMachine\My | Where-Object Subject -eq 'CN=LiberNT WDDM test' | Select-Object -First 1
Export-Certificate -Cert $c -FilePath C:\w\t\t.cer | Out-Null
certutil -f -addstore TrustedPublisher C:\w\t\t.cer
certutil -f -addstore Root C:\w\t\t.cer
mkdir C:\w\cat | Out-Null
Set-AuthenticodeSignature wddmgpu_um.dll -Certificate $c -HashAlgorithm SHA256 | Format-List
Copy-Item wddmgpu.sys,wddmgpu_um.dll,wddmgpu.inf C:\w\cat
Set-AuthenticodeSignature C:\w\cat\wddmgpu.sys -Certificate $c -HashAlgorithm SHA256 | Format-List
New-FileCatalog -Path C:\w\cat -CatalogFilePath C:\w\t\wddmgpu.cat -CatalogVersion 2.0
Set-AuthenticodeSignature C:\w\t\wddmgpu.cat -Certificate $c -HashAlgorithm SHA256 | Format-List
Copy-Item C:\w\cat\wddmgpu.sys C:\w\t -Force
C
    { cat <<'C'
cd /d C:\w\t
@REGDUMP@
if exist ran.txt goto crashed
echo 1 > ran.txt
powershell -NoProfile -ExecutionPolicy Bypass -File sign.ps1 > setup.txt 2>&1
pnputil /add-driver wddmgpu.inf /install >> setup.txt 2>&1
@OPTS@
pnputil /enum-devices /class Display /drivers >> setup.txt 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers >> setup.txt 2>&1
reg query HKLM\SOFTWARE\Microsoft\Windows\Dwm >> setup.txt 2>&1
if defined REGDUMP reg query HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers /s > gfxreg.txt 2>&1
if defined REGDUMP reg query HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318} /s >> gfxreg.txt 2>&1
if defined REGDUMP curl -s -T gfxreg.txt http://10.0.2.2:8471/gfxreg.txt
curl -s -T setup.txt http://10.0.2.2:8471/setup.txt
C
      echo "trun.exe list.txt out ${LIMIT:-60} http://10.0.2.2:8471"
      cat <<'C'
pnputil /enum-devices /class Display /drivers > after.txt 2>&1
curl -s -T after.txt http://10.0.2.2:8471/after.txt
curl -s -T C:\Windows\INF\setupapi.dev.log http://10.0.2.2:8471/setupapi.dev.log
powershell -NoProfile -Command "Get-WinEvent -FilterHashtable @{LogName='Application','System';StartTime=(Get-Date).AddMinutes(-10)} | Where-Object {$_.Message -match 'dwm|display|graphics'} | Select-Object TimeCreated,Id,Message | Format-List" > events.txt 2>&1
curl -s -T events.txt http://10.0.2.2:8471/events.txt
:crashed
for %%f in (out\*.txt) do curl -s -T %%f http://10.0.2.2:8471/%%~nxf
for %%f in (C:\Windows\Minidump\*.dmp C:\Windows\LiveKernelReports\WATCHDOG\*.dmp) do curl -s -T %%f http://10.0.2.2:8471/%%~nxf
shutdown /s /t 0
C
    } > "$W/pay/go.cmd"
    # ETW=1 records what the graphics kernel traces from MATRIX to the end of the tests. MATRIX="name:Value=1,Other=2 ..." restarts the device once per entry and records its state; REGOPTS="Value=1" applies to the tests
    python3 - "$W/pay/go.cmd" <<'Q'
import os, sys
KEY = r'HKLM\SYSTEM\CurrentControlSet\Services\wddmgpu'
DEV = r'"PCI\VEN_1234&DEV_4C57"'
out = []
def setting(v): n, x = v.split('='); out.append(r'reg add %s /v %s /t REG_DWORD /d %s /f > nul' % (KEY, n, x))
def restart():
    for a in ('disable', 'enable'): out.append('pnputil /%s-device /deviceid %s >> matrix.txt 2>&1' % (a, DEV))
    out.append('ping -n 4 127.0.0.1 > nul')
if os.environ.get('ETW'):
    out.append('logman create trace dxg -o C:\\w\\t\\dxg.etl -p Microsoft-Windows-DxgKrnl 0xffffffffffffffff 0xff -nb 64 256 -bs 1024 -ets > etw.txt 2>&1')
    if os.environ['ETW'] == '2': out.append('logman update trace dxg -p Microsoft-Windows-Dwm-Core 0xffffffffffffffff 0xff -ets >> etw.txt 2>&1')
for m in os.environ.get('MATRIX', '').split():
    out.append('echo == %s >> matrix.txt' % m)
    for v in m.split(':', 1)[1].split(','): setting(v)
    restart()
    out.append('pnputil /enum-devices /deviceid %s | findstr "Status Problem" >> matrix.txt' % DEV)
    out.append('wddmgpu_test.exe %s | findstr "executed" >> matrix.txt' % os.environ.get('MATRIXTEST', 'start'))
for v in os.environ.get('GFXDEL', '').split():
    out.append(r'reg delete HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers /v %s /f > nul' % v)
if os.environ.get('TDRDELAY'):
    out.append(r'reg add HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers /v TdrDelay /t REG_DWORD /d %s /f > nul' % os.environ['TDRDELAY'])
for v in os.environ.get('GFXSET', '').split():
    n, x = v.split('='); out.append(r'reg add HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers /v %s /t REG_DWORD /d %s /f > nul' % (n, x))
# FEATURES="1:Enabled=1 37:Enabled=1" sets Microsoft's documented overrides of the features for every display adapter
for v in os.environ.get('FEATURES', '').split():
    f, r = v.split(':'); n, x = r.split('=')
    for k in range(4):
        c = r'HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\%04d' % k
        out.append(r'reg query %s > nul 2>&1 && reg add %s\Features\%s /v %s /t REG_DWORD /d %s /f >> matrix.txt 2>&1' % (c, c, f, n, x))
if os.environ.get('REGOPTS'):
    for v in os.environ['REGOPTS'].split(): setting(v)
    restart()
after = []
if os.environ.get('ETW'):
    after.append('logman stop dxg -ets >> etw.txt 2>&1')
    after.append('tracerpt dxg.etl -o dxg.xml -of XML -y >> etw.txt 2>&1')
    for c in ('Admin', 'Operational'): after.append('wevtutil qe Microsoft-Windows-DxgKrnl-%s /f:text >> etw.txt 2>&1' % c)
    after.append('wevtutil qe System /c:40 /rd:true /f:text >> etw.txt 2>&1')
    for f in ('etw.txt', 'dxg.xml'): after.append('curl -s -T %s http://10.0.2.2:8471/%s' % (f, f))
if out: out.append('curl -s -T matrix.txt http://10.0.2.2:8471/matrix.txt')
s = open(sys.argv[1]).read().replace('@OPTS@', '\n'.join(out)).replace('pnputil /enum-devices /class Display /drivers > after.txt', '\n'.join(after + ['pnputil /enum-devices /class Display /drivers > after.txt'])); open(sys.argv[1], 'w').write(s)
Q
    sed -i "s/@REGDUMP@/${REGDUMP:+set REGDUMP=1}/" "$W/pay/go.cmd"
    sed -i 's/$/\r/' "$W/pay"/{run.cmd,go.cmd,sign.ps1,list.txt}
    serve "$R"
    # VGA=none leaves the test GPU as the only display adapter
    vm "$W/o.qcow2" "$W/vars.fd" ${VGA:+-vga $VGA} -device "{\"driver\":\"vfio-user-pci\",\"socket\":{\"type\":\"unix\",\"path\":\"$W/gpu\"}}"
    for i in $(seq $((secs / 5))); do sleep 5; kill -0 $VMPID 2>/dev/null || break; [ $((i % 4)) != 0 ] || shot "$R/screen.png"; done
    kill -0 $VMPID 2>/dev/null && echo "stopped after ${secs}s"; ls "$R";;
esac
