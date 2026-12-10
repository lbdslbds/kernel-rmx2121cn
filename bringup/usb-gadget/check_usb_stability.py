"""Validate a sustained real USB run without treating separate ADB transports as continuous."""
import json
import statistics
import sys
from pathlib import Path


def require(value, message):
    if not value:
        raise RuntimeError(message)


def analyze(rows):
    def take(name):
        return [r for r in rows if r['event'] == name]

    require(rows[-1]['event']=='passed' and not take('failed'),'incomplete')
    require(len(take('connected'))==len(take('passed'))==1,'sessions')
    connected=take('connected')[0]
    timed = rows[rows.index(connected):]
    require(all(b['seconds'] >= a['seconds'] for a, b in zip(timed, timed[1:])),
            'out-of-order observations')
    require(connected['uid']==2000 and connected['mtu3'] and connected['tphy'],'identity')
    poll=take('poll')
    require(len(poll)>200 and all(p['transport']==connected['transport'] and p['state']=='device' for p in poll),'transport')
    gap=max(b['seconds']-a['seconds'] for a,b in zip(poll,poll[1:]))
    require(gap<10,'observation gap')
    require(poll[0]['seconds'] - connected['seconds'] < 10 and
            rows[-1]['seconds'] - poll[-1]['seconds'] < 10, 'missing transport coverage')
    samples=take('sample')
    first,last=samples[0],samples[-1]
    duration=last['uptime']-first['uptime']
    require(duration>=300 and len(samples)>=30,'coverage')
    for a,b in zip(samples,samples[1:]):
        require(b['uptime']>a['uptime'] and b['irq']>=a['irq'],'non-monotonic readout')
        require(abs((b['uptime']-first['uptime'])-(b['seconds']-first['seconds']))<3,'elapsed time')
        require(a['boot_hash']==b['boot_hash'],'boot changed')
    require(last['irq']>first['irq'],'no IRQ progress')
    idle0,=take('idle-start')
    idle1,=take('idle-end')
    idle=idle1['seconds']-idle0['seconds']
    require(idle>=88 and not any(idle0['seconds']<r['seconds']<idle1['seconds'] for r in samples+take('transfer')),'idle coverage')
    require(any(r['seconds'] < idle0['seconds'] for r in take('transfer')) and
            any(r['seconds'] >= idle1['seconds'] for r in take('transfer')),
            'need transfers before and after idle')
    transfers=take('transfer')
    require(len(transfers)>=10 and all(r['request_sha256_ok'] and r['zero_ok'] and r['pattern_ok'] for r in transfers),'payloads')
    states=[r['rgu'] for r in samples]
    require(all(states),'missing watchdog state')
    start,end=states[0],states[-1]
    ticks=start['length']>>5&2047
    require(start['mode']&1 and ticks==start['ticks'] and ticks>=64,'not an inherited running timer')
    for v in states:
        require(all(v[k]==start[k] for k in ('mode','length','status','ticks','reason','initial')),'boot values changed')
        require(v['live_mode']==start['mode'] and v['live_length']==start['length'],'timer settings changed')
    require(all(b['pings']>=a['pings']>0 for a,b in zip(states,states[1:])),'ping count regressed')
    delta=end['pings']-start['pings']
    require(abs(delta-duration/(ticks//64/2))<2,'unexpected service cadence')
    slopes=[]
    rises=0
    for a,b in zip(samples,samples[1:]):
        dt=b['uptime']-a['uptime']
        dp=b['rgu']['pings']-a['rgu']['pings']
        dc=b['rgu']['counter']-a['rgu']['counter']
        if dp==0:slopes.append(-dc/dt)
        elif dp==1 and dc>0:rises+=1
    return dict(kernel=connected['release'],uid=2000,one_transport=True,boot_id_hash_available=bool(first['boot_hash']),
        uptime_start=first['uptime'],uptime_end=last['uptime'],observed_seconds=round(duration,2),
        shell_idle_seconds=round(idle,2),transport_polls=len(poll),max_poll_gap_seconds=round(gap,3),
        shell_samples=len(samples),irq_start=first['irq'],irq_end=last['irq'],transfer_rounds=len(transfers),
        request_sha256_checks=len(transfers),verified_8192_byte_responses=2*len(transfers),
        boot_category=start['reason'],initial_mode=hex(start['mode']),initial_length=hex(start['length']),
        initial_status=hex(start['status']),ticks=ticks,nominal_stage_seconds=ticks/64,
        core_interval_seconds=ticks//64/2,mode_and_length_unchanged_at_all_samples=True,
        reloads_start=start['pings'],reloads_end=end['pings'],observed_reloads=delta,
        raw_counter_rises_across_single_reload=rises,
        intervals_without_reload=len(slopes),
        median_raw_countdown_per_second=round(statistics.median(slopes),1) if slopes else None,
        distinct_raw_counter_samples=len(set(r['counter'] for r in states)),
        raw_counter_changed_across_reload=any(r['before']!=r['after'] for r in states))

if __name__=='__main__':
    if len(sys.argv)!=2:
        raise SystemExit('usage: check_usb_stability.py observations.jsonl')
    rows=list(map(json.loads,Path(sys.argv[1]).read_text(encoding='utf8').splitlines()))
    print(json.dumps(analyze(rows),indent=2))
