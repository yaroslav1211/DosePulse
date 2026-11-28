#!/usr/bin/env python3
"""Decode real Wokwi VCD UART and marker timing; no firmware timing inputs."""
from __future__ import annotations

import argparse
from bisect import bisect_right
from collections import Counter
from dataclasses import dataclass
import gzip
import json
import math
from pathlib import Path
import re

UNITS = {"s": 1e9, "ms": 1e6, "us": 1e3, "ns": 1, "ps": 1e-3}


def parse(path):
    op = gzip.open if path.suffix == ".gz" else open
    sym, waves = {}, {}
    t = 0
    scale = None
    with op(path, "rt", encoding="ascii") as f:
        for line in f:
            line = line.strip()
            if line.startswith("$timescale "):
                m = re.search(r"(\d+)\s*([munp]?s)", line)
                scale = int(m[1]) * UNITS[m[2]]
            elif line.startswith("$var "):
                _, _, _, ident, name, *_ = line.split()
                sym[ident] = name
                waves[name] = []
            elif line.startswith("#"):
                t = round(int(line[1:]) * scale)
            elif line and line[0] in "01" and line[1:] in sym:
                seq = waves[sym[line[1:]]]
                bit = int(line[0])
                if not seq or seq[-1][1] != bit:
                    seq.append((t, bit))
    return waves, t


@dataclass
class Frame:
    start: float
    end: float
    text: str


def uart(edges, baud=115200):
    if not edges:
        return [], 0
    timestamps, values = list(zip(*edges))
    period = 1e9 / baud
    cursor = -1.0
    acc = bytearray()
    frames = []
    framing = 0

    def level(t):
        return values[max(0, bisect_right(timestamps, t) - 1)]

    start = 0.0
    for i, (t, value) in enumerate(edges):
        if value or not i or not values[i-1] or t < cursor:
            continue
        if not level(t + 9.5 * period):
            framing += 1
            continue
        cursor = t + 9.85 * period
        byte = sum(level(t + (j + 1.5) * period) << j for j in range(8))
        if not acc:
            start = t
        if byte == 10:
            frames.append(Frame(start, t + 10 * period, acc.decode("ascii", errors="replace").rstrip("\r")))
            acc.clear()
        else:
            acc.append(byte)
    return frames, framing


def stats_us(data):
    data = sorted(x / 1000 for x in data)
    if not data:
        return {"n": 0}
    return {"n": len(data), "min": data[0], "avg": sum(data) / len(data), "max": data[-1],
            "p99": data[max(0, math.ceil(.99 * len(data)) - 1)]}


def edge_pairs(waves, channel, start, until, active=1):
    samples = [(t, v) for t, v in waves[channel] if start <= t <= until]
    starts = [t for t,v in samples if v == active]
    durations = [b-a for (a,v),(b,w) in zip(samples, samples[1:]) if v == active and w != v]
    return starts, durations


def summarize(waves, start, stop, event):
    output = {}
    for name, chan, active in (("imu", "D2", 1), ("hx", "D3", 1), ("adc", "D4", 1), ("sd_cs", "D6", 0)):
        if chan not in waves or name == "hx" and event:
            continue
        xs, durations = edge_pairs(waves, chan, start, stop, active)
        output[name] = {"interval_us": stats_us(b-a for a,b in zip(xs,xs[1:])),
                        "duration_us": stats_us(durations)}
    if event and {"D3", "D6", "D7"} <= waves.keys():
        xs, _ = edge_pairs(waves, "D3", start, stop)
        ys, _ = edge_pairs(waves, "D7", start, stop)
        cs = [t for t,v in waves["D6"]]
        levels = [v for t,v in waves["D6"]]
        delays = []
        overlap = 0
        for x in xs:
            j = bisect_right(ys, x)
            if j < len(ys) and 0 < ys[j] - x <= 200000000:
                delays.append(ys[j]-x)
            at = bisect_right(cs, x) - 1
            overlap += at >= 0 and levels[at] == 0
        output["motion"] = {"physical_events": len(xs), "inside_sd_cs": overlap,
                            "no_reaction_within_200ms": len(xs) - len(delays), "lag_us": stats_us(delays),
                            "over_100ms": sum(t > 100000000 for t in delays)}
    return output


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("vcd", type=Path)
    p.add_argument("--event", action="store_true")
    p.add_argument("--inputs", type=Path, help="actual capture channel mapping from this run")
    p.add_argument("--window-ms", type=int, help="fixed common MCU/VCD interval after zero-metrics ACK")
    p.add_argument("--out", type=Path, required=True)
    args = p.parse_args()
    waves, stop = parse(args.vcd)
    raw_waves = waves
    mapped = {}
    if args.inputs:
        config = json.loads(args.inputs.read_text())
        mapped = {pin: raw_waves.get(f'D{i}', [])
                  for i, pin in enumerate(config['vcd_channels']) if pin}
        canonical = {'D0':'nucleo:PA3', 'D1':'nucleo:PA7', 'D2':'nucleo:PA6',
                     'D3':'stim:EVENT' if args.event else 'nucleo:PA9',
                     'D4':'nucleo:PB0', 'D5':'nucleo:PA2', 'D6':'nucleo:PA4',
                     'D7':'nucleo:PA10'}
        waves = {channel:mapped[pin] for channel,pin in canonical.items() if pin in mapped}
    rx, rx_bad = uart(waves.get("D0", []))
    tx, tx_bad = uart(waves.get("D5", []))
    epoch = next((f.end for f in tx if f.text.startswith("ACK zero-metrics")), 0)
    end = next((f.start for f in tx if f.text.startswith("MET t=") and f.start > epoch), stop)
    if args.window_ms:
        end = min(end, epoch + args.window_ms*1_000_000)
    relevant = [f for f in rx if epoch < f.end < end]
    result = summarize(waves, epoch, end, args.event)
    last_imu = next((t for t,bit in reversed(waves.get('D2', [])) if bit == 1), None)
    if last_imu is not None:
        silence = max(0, stop-last_imu)
        result['imu_capture_tail'] = {'last_start_ns':last_imu, 'capture_end_ns':stop,
                                      'silence_us':silence/1000,
                                      'unobserved_20ms_releases_lower_bound':max(0, int(silence//20_000_000)-1)}
    result.update(epoch_ns=epoch, end_ns=end, rx_framing_errors=rx_bad, tx_framing_errors=tx_bad,
                  rx_lines=len(rx), tx_lines=len(tx), input=dict(Counter(f.text.split()[0] for f in relevant if f.text.split())))
    if 'nucleo:PB2' in mapped:
        tick = [(t, bit) for t, bit in mapped['nucleo:PB2'] if epoch <= t <= end]
        durations = [b-a for (a,x),(b,y) in zip(tick,tick[1:]) if x == 1 and y == 0]
        result['kernel_tick_gpio_us'] = stats_us(durations)
        result['kernel_tick_gpio_fraction_pct'] = 100*sum(durations)/(end-epoch) if end > epoch else None
        result['kernel_tick_scope'] = 'xPortSysTickHandler GPIO interval; excludes HAL, exception entry/exit and GPIO instrumentation'
    if 'nucleo:PB1' in mapped:
        result['switch_marker_edges'] = sum(epoch < t < end for t,bit in mapped['nucleo:PB1'])
    heart = [(f.start, int(m[1])) for f in tx if epoch <= f.start <= end and (m := re.match(r"HEART t=(\d+)", f.text))]
    comparable = [((b-a)/1000 - (z-y)*1000) for (a,y),(b,z) in zip(heart,heart[1:]) if z > y]
    result["clock_delta_abs_us"] = stats_us(abs(x)*1000 for x in comparable)
    for name, inp, out in (("status", r"status$", "S "), ("commit", r"(?:accept|reject)$", "ACK t="),
                           ('tare', r'tare$', 'ACK tare'), ('portion', r'portion$', 'ACK portion')):
        sent = [f for f in relevant if re.fullmatch(inp, f.text)]
        received = [f for f in tx if epoch < f.start < end and f.text.startswith(out)]
        comparable = len(sent) == len(received) and all(a.end < b.end for a,b in zip(sent, received))
        result[name] = {"requests": len(sent), "replies": len(received),
                        "end_to_end_us": stats_us(b.end-a.end for a,b in zip(sent,received)) if comparable else None}
        tail = [frame for frame in sent if frame.end > max((x.end for x in received), default=epoch)]
        result[name]['unanswered_tail_requests'] = len(tail)
        if tail:
            result[name]['oldest_tail_wait_at_capture_end_us'] = max(0, stop-tail[0].end)/1000
    args.out.write_text(json.dumps(result, indent=2) + "\n")
    for name, data in [("rx", rx), ("tx", tx)]:
        path = args.out.with_suffix(f".{name}.tsv")
        with path.open("w") as f:
            f.write("start_ns\tend_ns\tdecoded_ascii\n")
            for frame in data:
                f.write(f"{round(frame.start)}\t{round(frame.end)}\t{frame.text}\n")
    print(args.out)


if __name__ == "__main__":
    main()
