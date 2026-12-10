"""Host-only regression tests. No USB device or compiler required."""
import contextlib,hashlib,io,json,runpy,subprocess,sys,tempfile,time,unittest
from pathlib import Path
from unittest.mock import patch
from check_usb_stability import analyze
SCRIPT=Path(__file__).resolve().with_name('observe_usb_stability.py')

class Monitor(unittest.TestCase):
    def exercise(self,failure=''):
        elapsed=0.
        def sleep(n):
            nonlocal elapsed
            elapsed+=n
        def response(args,**kw):
            nonlocal elapsed
            elapsed+=.02
            if args[1]=='devices' and failure=='timeout' and elapsed>120:
                raise subprocess.TimeoutExpired(args,6)
            if args[1]=='devices':
                tid=2 if failure=='transport' and elapsed>120 else 1
                payload=f'RMX2121DIAG device model:diag transport_id:{tid}\n'.encode()
            else:
                cmd=args[-1]
                assert args[1:4]==['-t','1','shell']
                if cmd.startswith('uname'):
                    payload=b'6.18.33-rmx2121-usb-device\n2000\n/mtu3\n/mtk-tphy\n'
                elif cmd.startswith('cat /proc/uptime'):
                    up=elapsed+7-(48 if failure=='reset' and elapsed>120 else 0)
                    payload=(f'{up} 0\nconfigured\nhigh-speed\nreason=1 mode=0x1 length=0xffe0 ticks=2047 '
                             f'status=0 initial=31 live_mode=1 live_length=0xffe0 counter=20 before=16 after=31 pings={1+int(up/15.5)}\n'
                             f'absent\n13: {int(up*10)} 0 0 GICv3 128 Level 11201000.usb\n').encode()
                elif cmd.startswith('printf %s '):
                    payload=hashlib.sha256(cmd.split()[2].encode()).hexdigest().encode()+b'  -\n'
                elif cmd.startswith('head '):
                    payload=bytes(8191 if failure=='short' else 8192)
                elif cmd.startswith('i=0;'):
                    payload=b''.join(b'%08x'%i for i in range(1024))
                elif cmd=='id -u':
                    payload=b'2000\n'
                else:raise AssertionError(cmd)
            return subprocess.CompletedProcess(args,0,payload,b'')
        with tempfile.TemporaryDirectory() as work,contextlib.chdir(work):
            Path('device').mkdir()
            with patch.object(time,'monotonic',lambda:elapsed),patch.object(time,'sleep',sleep), \
                 patch.object(subprocess,'run',response),patch.object(sys,'argv',[str(SCRIPT),'device/mock-stability.jsonl']), \
                 contextlib.redirect_stdout(io.StringIO()):
                if failure:
                    with self.assertRaises(subprocess.TimeoutExpired if failure=='timeout' else RuntimeError):runpy.run_path(str(SCRIPT),run_name='__main__')
                else:runpy.run_path(str(SCRIPT),run_name='__main__')
            rows=list(map(json.loads,Path('device/mock-stability.jsonl').read_text().splitlines()))
            self.assertEqual(rows[-1]['event'],'failed' if failure else 'passed')
            return rows
    def test_idle_and_active(self):
        rows=self.exercise()
        idle=[r['seconds'] for r in rows if r['event'].startswith('idle-')]
        self.assertGreaterEqual(idle[1]-idle[0],89)
        self.assertFalse(any(idle[0]<r['seconds']<idle[1] and r['event'] in ('sample','transfer') for r in rows))
        self.assertGreaterEqual(analyze(rows)['observed_reloads'],18)
        points=[r for r in rows if r['event']=='sample']
        points[-1]['rgu']['live_length']=0
        with self.assertRaises(RuntimeError):analyze(rows)
        points[-1]['rgu']['live_length']=0xffe0
        for r in points:r['rgu']['pings']=1
        with self.assertRaises(RuntimeError):analyze(rows)
    def test_timed_server_timeout(self):self.exercise('timeout')
    def test_disconnect(self):self.exercise('transport')
    def test_uptime_jump_during_idle(self):self.exercise('reset')
    def test_short_binary(self):self.exercise('short')
if __name__=='__main__':unittest.main()
