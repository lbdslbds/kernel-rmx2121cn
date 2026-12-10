"""One physical diagnostic ADB transport, serial shell traffic, no phone writes."""
import argparse
import datetime
import hashlib
import json
import re
import secrets
import subprocess
import time
from pathlib import Path
from check_usb_stability import require


def save(event,**data):
    row=dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
             seconds=round(time.monotonic()-start,3),event=event,**data)
    log.write(json.dumps(row)+'\n')
    log.flush()
    if event!='poll': print(json.dumps(row),flush=True)
def cmd(*args,timeout=6):
    cp=subprocess.run([str(ADB),*args],capture_output=True,timeout=timeout)
    if cp.returncode:raise RuntimeError('ADB request failed')
    return cp.stdout
def transport():
    rows=re.findall(rb'^RMX2121DIAG\s+(\S+).*?transport_id:(\d+)',cmd('devices','-l'),re.M)
    return tuple(x.decode() for x in rows[0]) if len(rows)==1 else ('absent','0')
def shell(s,timeout=6):
    return cmd('-t',tid,'shell',s,timeout=timeout)
def lines(s):
    return shell(s).decode('ascii').strip().splitlines()
def sample():
    raw=lines('cat /proc/uptime; cat /sys/class/udc/*/state; cat /sys/class/udc/*/current_speed; '
              'cat /sys/bus/platform/drivers/rmx-inherited-toprgu/*/handoff; '
              'if [ -r /proc/sys/kernel/random/boot_id ]; then cat /proc/sys/kernel/random/boot_id; else echo absent; fi; '
              'grep 11201000 /proc/interrupts')
    require(len(raw)>=6,'short sample')
    up=float(raw[0].split()[0])
    require(raw[1:3]==['configured','high-speed'],'link state')
    rgu={}
    if raw[3].startswith('reason='):
        rgu={k:int(v,0) for k,v in (s.split('=') for s in raw[3].split())}
    boot=hashlib.sha256(raw[4].encode()).hexdigest() if re.fullmatch('[0-9a-f-]{36}',raw[4]) else None
    irq=sum(map(int,re.search(r'^\s*\d+:\s*((?:\d+\s+)+)GIC',raw[5])[1].split()))
    save('sample',uptime=up,boot_hash=boot,irq=irq,rgu=rgu)
    return up,boot,irq,rgu

pattern=b''.join(b'%08x'%j for j in range(1024))
def transfer():
    challenge=secrets.token_hex(768)
    digest=shell('printf %s '+challenge+' | sha256sum').split()[0]
    zero=shell('head -c 8192 /dev/zero')
    data=shell("i=0; while [ $i -lt 1024 ]; do printf '%08x' $i; i=$((i+1)); done",12)
    results=dict(request_sha256_ok=digest==hashlib.sha256(challenge.encode()).hexdigest().encode(),
                 zero_ok=zero==bytes(8192),pattern_ok=data==pattern)
    save('transfer',**results)
    require(all(results.values()),'transfer mismatch')

def run():
    global tid,start
    last=None
    while time.monotonic()-start<90:
        try:
            state,tid=transport()
        except subprocess.TimeoutExpired:
            # Enumeration can block the host server. Once timing starts,
            # a timeout must still fail the continuous observation.
            save('waiting-for-server')
            continue
        if (state,tid)!=last:
            save('waiting',state=state,transport=tid)
            last=state,tid
        if state=='device':break
        time.sleep(.6)
    else:raise RuntimeError('diagnostic ADB unavailable')
    start=time.monotonic()
    ident=lines('uname -r; id -u; readlink /sys/bus/platform/devices/11201000.usb/driver; readlink /sys/bus/platform/devices/rmx-tphy/driver')
    require(ident[:2]==['6.18.33-rmx2121-usb-device','2000'] and ident[2].endswith('/mtu3') and
            ident[3].endswith('/mtk-tphy'),'diagnostic identity')
    save('connected',transport=tid,release=ident[0],uid=2000,mtu3=True,tphy=True)
    initial_time=time.monotonic()
    first=prev=sample()
    transfer()
    last_shell=time.monotonic()
    last_check=last_shell
    idle=False
    while True:
        now=time.monotonic()
        elapsed=now-start
        state,current=transport()
        save('poll',state=state,transport=current)
        require((state,current)==('device',tid),'transport changed')
        # Poll only the local server during the idle window. Never issue
        # shell commands or open the watchdog node during that interval.
        if 90<=elapsed<180:
            if not idle:save('idle-start');idle=True
        elif now-last_shell>=5 or elapsed>=305:
            if idle:save('idle-end');idle=False
            point=sample()
            require(point[0]>prev[0] and point[1]==first[1],'kernel restarted')
            require(abs((point[0]-first[0])-(time.monotonic()-initial_time))<3,'uptime differs from host elapsed time')
            if now-last_check>=18 or elapsed>=305:
                transfer()
                last_check=time.monotonic()
            prev=point
            last_shell=time.monotonic()
            if elapsed>=305:break
        time.sleep(.95)
    require(prev[0]-first[0]>=300 and prev[2]>first[2],'uptime/IRQ')
    require(lines('id -u')==['2000'] and transport()==('device',tid),'final shell')
    save('passed',elapsed_uptime=round(prev[0]-first[0],2),same_boot_hash=bool(first[1]),
         same_transport=True,ping_delta=prev[3].get('pings',0)-first[3].get('pings',0))
if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--adb', default='adb', help='path to the platform-tools adb client')
    parser.add_argument('out', type=Path, help='new local JSONL observations file')
    args = parser.parse_args()
    ADB = args.adb
    start = time.monotonic()
    with args.out.open('x', encoding='utf8') as log:
        try:
            run()
        except Exception as e:
            save('failed', reason=str(e)[:120] if isinstance(e, RuntimeError) else type(e).__name__)
            raise
