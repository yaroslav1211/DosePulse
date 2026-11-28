#!/usr/bin/env python3
"""Independent DosePulse boundary, UART-overrun and interrupted-write checks."""
import argparse
import hashlib
import json
from pathlib import Path
import traceback

from lab3_collect import Run, check_card, fields, stop_and_wait
from lab3_followup import finish, ready, wait_state


def exercise(run, mode):
    if mode == 'uart-bursts':
        if not run.heart:
            run.prefix('HEART ', 30)
        # Inject the load even if progress fails before SD readiness.
        # The input is anchored to the first observed MCU heartbeat.
        if not getattr(run, 'forced_uart_bursts', False):
            run.t(2000)
            run.cmd('zero-metrics', 'ACK zero-metrics')
        measured = {'start_mcu_ms':run.ms, 'failures':[], 'records':[], 'final_seq':0, 'bursts':[]}
        run.burst_results = measured['bursts']
        for count in [30, 100]:
            before = run.statuses
            run.send('\n'.join(['status']*count))
            try:
                if count == 30:
                    run.until(lambda line: run.statuses-before >= 30, 10)
                else:
                    run.t(run.ms+2000)
            except TimeoutError as exc:
                measured['failures'].append(str(exc))
            measured['bursts'].append({'sent':count, 'replies':run.statuses-before})
        # A delimiter is the public protocol's resynchronization after a lost
        # tail byte; preserve the overflow and all missing-response evidence.
        run.send('')
        run.during(.2/max(.35, run.sim_scale))
        run.cmd('metrics', 'MET end')
        measured['flood_metrics'] = run.metrics
        measured['recovered_status'] = run.status()
        measured['end_mcu_ms'] = run.ms
        if measured['bursts'][0]['replies'] != 30:
            measured['failures'].append('30-command burst reply loss')
        if not (run.metrics['t']['rx_lost'] or run.metrics['t']['rx_error']):
            measured['failures'].append('100-command burst did not expose overrun')
        return measured
    if mode == 'faults':
        if not run.heart:
            run.prefix('HEART ', 30)
        run.ensure(lambda h: h['stable'] == 1)
        run.cmd('zero-metrics', 'ACK zero-metrics')
        measured = {'start_mcu_ms': run.ms, 'failures': [], 'faults': [], 'records': [], 'final_seq': 0}
        run.fault_results = measured['faults']
        for repeat in range(10):
            for device, bit in [('s', 2), ('h', 1), ('i', 2)]:
                row = {'repeat':repeat, 'fault':device}
                for value, label in [(1, 'invalidated'), (0, 'recovered')]:
                    epoch = run.stim(f'{device}{value}')
                    while True:
                        status = run.status()
                        elapsed = status['t']-epoch
                        if elapsed > 1500:
                            raise AssertionError(f'fault {device} {label} late:{elapsed}ms {status}')
                        if bool(status['flags'] & bit) == (value == 0):
                            assert not status['flags'] & 16, status
                            row[label+'_upper_ms'] = elapsed
                            break
                        run.during(.05 / max(.35, run.sim_scale))
                measured['faults'].append(row)
                run.host.write(json.dumps({'fault_result':row})+'\n')
                wait_state(run, lambda s: bool(s['flags'] & 16), 'fresh stable after sensor recovery')
        measured['end_mcu_ms'] = run.ms
        return measured
    first, start = run.begin()
    assert first == 0, first
    run.cmd('tare', 'ACK tare')
    measured = {'start_mcu_ms': start, 'failures': []}
    if mode == 'boundary':
        for seq, (raw, verdict) in enumerate([(210, 'ACCEPTED'), (205, 'TOLERANCE'),
                                             (206, 'ACCEPTED'), (214, 'ACCEPTED'),
                                             (215, 'TOLERANCE')], 1):
            finish(run, raw, seq, verdict)
            if seq == 1:
                run.stim('m0')
                run.during(.42 / max(.35, run.sim_scale))
                run.stim('m210')
                run.during(.4 / max(.35, run.sim_scale))
                assert run.status()['phase'] == 5, 'brief unloading released next portion'
            run.stim('m0')
            ready(run, seq)
        measured['boundary_counts'] = [210, 205, 206, 214, 215]
    elif mode == 'flood':
        measured['rates'] = []
        for hz in [1, 5, 10, 20, 50, 100]:
            run.host.write(json.dumps({'rate_hz': hz, 'known_mcu_ms': run.ms})+'\n')
            run.cmd('zero-metrics', 'ACK zero-metrics')
            before = run.statuses
            epoch = run.ms
            run.rate = hz
            run.t(epoch + 6500)
            run.rate = 0
            run.t(run.ms + 1000)
            run.cmd('metrics', 'MET end')
            measured['rates'].append({'configured_hz': hz, 'start_mcu_ms': epoch,
                                     'end_mcu_ms': run.ms, 'status_replies': run.statuses-before,
                                     'metrics': json.loads(json.dumps(run.metrics))})
        run.cmd('zero-metrics', 'ACK zero-metrics')
        before = run.statuses
        run.send('\n'.join(['status']*30))
        run.t(run.ms + 2000)
        measured['burst30_replies'] = run.statuses-before
        # Execute the deliberate overrun even if the smaller burst missed replies.
        run.send('\n'.join(['status']*100))
        run.t(run.ms + 2000)
        run.cmd('metrics', 'MET end')
        measured['flood_metrics'] = run.metrics
        measured['recovered_status'] = run.status()
        if measured['burst30_replies'] != 30:
            measured['failures'].append('burst30 reply loss')
        counters = run.metrics['t']
        if not (counters['rx_lost'] or counters['rx_error']):
            measured['failures'].append('100-command flood did not expose overrun')
        s = measured['recovered_status']
        if s['phase'] != 1 or not s['flags'] & 32:
            measured['failures'].append('no valid recovery after UART flood')
    elif mode == 'powercut':
        for seq in range(1, 7):
            run.cmd('portion', 'ACK portion')
            row = run.commit('OPERATOR', manual=True)
            assert row['seq'] == seq and row['net'] == 0, row
            ready(run, seq)
        run.cmd('portion', 'ACK portion')
        run.stim('m210')
        wait_state(run, lambda s: s['phase'] == 3 and s['net'] == 500000 and s['flags'] & 16,
                   'stable before interrupted write')
        run.cmd('arm-cut', 'ACK arm-cut')
        cut = fields(run.cmd('accept', 'CUT '))
        assert cut['seq'] == 7 and cut['exchange'] == 96, cut
        run.prefix('BOOT ', 15)
        restored = fields(run.prefix('JOURNAL ', 30))
        assert restored['seq'] in (6, 7), restored
        assert run.status()['phase'] == 5
        run.stim('m0')
        ready(run, restored['seq'])
        measured.update(cut=cut, restored=restored)
    measured.update(end_mcu_ms=run.ms, records=run.export())
    if mode == 'powercut':
        records = {row['seq']:row for row in measured['records']}
        assert records[6]['result'] == 'OPERATOR' and records[6]['net'] == 0
        if 7 in records:
            assert records[7]['result'] == 'ACCEPTED' and records[7]['net'] == 500000 and records[7]['target'] == 500
    measured['final_seq'] = max((row['seq'] for row in measured['records']), default=0)
    return measured


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('dest', type=Path)
    p.add_argument('mode', choices=['boundary', 'flood', 'powercut', 'faults', 'uart-bursts'])
    a = p.parse_args()
    d = a.dest.resolve()
    cfg = json.loads((d/'inputs.json').read_text())
    result = {'mode': a.mode, 'input': cfg}
    run = None
    error = None
    try:
        run = Run(cfg, d)
        run.forced_uart_bursts = bool(cfg.get('forced_uart_bursts', False))
        if cfg.get('rtos') and not run.forced_uart_bursts:
            run.prefix('HEART ', 30)
            run.cmd('tasks', 'OS end')
        result.update(exercise(run, a.mode))
        run.cmd('metrics', 'MET end')
        if cfg.get('rtos'):
            run.cmd('tasks', 'OS end')
        result.update(metrics=run.metrics, boots=run.reboots, first_valid_ms=run.first,
                      first_valid_previous=run.first_epochs, os_snapshots=run.os_snapshots,
                      observed_commits=len(run.acks), status_replies=run.statuses)
        if result['failures']:
            error = '; '.join(result['failures'])
    except Exception as exc:
        error = f'{type(exc).__name__}: {exc}'
        result['traceback'] = traceback.format_exc()
    finally:
        if run:
            result.update(last_heart=run.heart, observed_commits=len(run.acks),
                          boots=run.reboots, first_valid_ms=run.first)
            if hasattr(run, 'fault_results'):
                result['fault_results'] = run.fault_results
            if hasattr(run, 'burst_results'):
                result['burst_results'] = run.burst_results
            run.close()
        print('measurement ended:', error or 'checks completed', flush=True)
        try:
            stop_and_wait(d, True)
            assert (d/'capture.vcd').stat().st_size > 200
            if 'final_seq' in result:
                result['card_crc'] = check_card(d/'card.img', result['final_seq'])
                assert {str(row['seq']):row['crc'] for row in result['records']} == result['card_crc']
            result['sha256'] = {name: hashlib.sha256((d/name).read_bytes()).hexdigest()
                                for name in ['uart.raw', 'host.jsonl', 'card.img', 'firmware.elf', 'capture.vcd']
                                if (d/name).exists()}
            assert result['sha256']['firmware.elf'] == cfg['sha256']['firmware.elf']
        except Exception as exc:
            error = (error+'; ' if error else '') + f'{type(exc).__name__}: {exc}'
        result.update(status='failed' if error else 'verified')
        if error:
            result['error'] = error
        tmp = d/'component.result.tmp'
        tmp.write_text(json.dumps(result, indent=2)+'\n')
        tmp.replace(d/'component.result.json')
        print(a.mode, result['status'], error or '', flush=True)


if __name__ == '__main__':
    main()
