#!/usr/bin/env python3
"""Drive one owned Wokwi run and validate the MCU time and raw journal."""
from __future__ import annotations

import argparse
from collections import Counter, deque
import hashlib
import json
from pathlib import Path
import random
import re
import struct
import subprocess
import time
import traceback
import zlib

import serial

KV = re.compile(r"(\w+)=([^\s]+)")
REASONS = {"ACCEPTED": 1, "TOLERANCE": 2, "OPERATOR": 3}
FIRST_SECTOR = 4096


def fields(line):
    result = {}
    for k, v in KV.findall(line):
        result[k] = int(v) if v.lstrip("-").isdigit() and k != "crc" else v
    return result


def record(line):
    r = fields(line)
    crc = zlib.crc32(struct.pack("<4sBBBBIIiiII", b"DPJ1", 1, REASONS[r["result"]], 24, 0,
                                  r["seq"], r["ms"], r["tare"], r["net"], r["target"], r["stable_ms"]))
    if r["schema"] != 1 or crc != int(r["crc"], 16):
        raise AssertionError(f"record CRC mismatch: {line}")
    return r


def check_card(path, seq):
    valid = {}
    with path.open("rb") as f:
        f.seek(FIRST_SECTOR * 512)
        for i in range(64):
            data = f.read(512)
            if data[:4] != b"DPJ1":
                continue
            _, schema, result, size, _, n, *_ = struct.unpack("<4sBBBBIIiiIII", data[:36])
            if schema != 1 or result not in (1, 2, 3) or size != 24 or (n - 1) % 64 != i:
                continue
            if zlib.crc32(data[:32]) == struct.unpack_from("<I", data, 32)[0]:
                valid[n] = f"{zlib.crc32(data[:32]):08x}"
    expected = set(range(max(1, seq - 31), seq + 1))
    if not expected <= set(valid) or max(valid, default=0) != seq:
        raise AssertionError(f"wrong persisted sequence range, expected through {seq}, got {list(sorted(valid))}")
    return {str(n): valid[n] for n in sorted(expected)}


class Run:
    def __init__(self, cfg, dest):
        deadline = time.monotonic() + 120
        while True:
            try:
                self.uart = serial.serial_for_url(f'rfc2217://127.0.0.1:{cfg["port"]}', 115200,
                                                  timeout=.008)
                break
            except (OSError, serial.SerialException):
                if time.monotonic() >= deadline:
                    raise
                time.sleep(.2)
        self.expected_build_id=cfg.get("expected_build_id","")
        self.os_snapshot_at_ready=cfg.get("os_snapshot_at_ready",False)
        self.os_snapshots=[]
        self.current_os=None
        self.dest = dest
        self.raw = (dest / "uart.raw").open("wb", buffering=0)
        self.host = (dest / "host.jsonl").open("w", buffering=1)
        self.started = time.monotonic()
        self.input = bytearray()
        self.lines = deque()
        self.ms = 0
        self.heart = {}
        self.hearts = []
        self.acks = []
        self.counts = Counter()
        self.metrics = {}
        self.first = {}
        self.first_epochs = []
        self.reboots = 0
        self.next_status = None
        self.next_export = None
        self.statuses = 0
        self.refusals = []
        self.finished_exports = []
        self.rate = 0
        self.next_send = 0
        self.host_heart = self.started
        self.sim_scale = 1.0
        self.progress = None

    def send(self, cmd):
        self.host.write(json.dumps({"send": cmd, "known_mcu_ms": self.ms,
                                    "host_s": time.monotonic() - self.started}) + "\n")
        self.uart.write((cmd + "\n").encode("ascii"))

    def close(self):
        self.uart.close()
        self.raw.close()
        self.host.close()

    def parse(self, line):
        f = fields(line)
        if line.startswith("HEART "):
            h = time.monotonic()
            if self.heart and f["t"] >= self.heart["t"]:
                delta = (h - self.host_heart) * 1000
                if delta > 100:
                    self.sim_scale = .9 * self.sim_scale + .1 * (f["t"] - self.heart["t"]) / delta
            self.heart = f
            self.hearts.append((f["t"], f["us"], f["heap"], f["seq"]))
            self.host_heart = h
            self.ms = f["t"]
            if self.progress:
                start, host_start, length = self.progress
                if self.ms - start >= 180000:
                    elapsed = max(1, time.monotonic() - host_start)
                    measured = self.ms - start
                    live = {"mcu_ms": self.ms, "interval_mcu_ms": measured, "commits": len(self.acks),
                            "host_elapsed_s": elapsed, "boots": self.reboots,
                            "expected_remaining_host_s": (length - measured) * elapsed / measured}
                    (self.dest / "S2.first3min.json").write_text(json.dumps(live, indent=2) + "\n")
                    self.progress = None
            if self.next_status is not None and self.ms >= self.next_status:
                self.send("status")
                self.next_status += 10000
            if self.next_export is not None and self.ms >= self.next_export:
                self.send("export")
                self.next_export += 2000
        elif line.startswith("OS "):
            if line=="OS end":
                self.os_snapshots.append(self.current_os);self.current_os=None
            elif self.current_os is None:
                self.current_os={"header":fields(line),"tasks":[]}
        elif line.startswith("TASK ") and self.current_os is not None:
            self.current_os["tasks"].append(fields(line))
        elif line.startswith("BOOT "):
            if self.expected_build_id and f"build={self.expected_build_id} " not in line:
                raise AssertionError(f"actual BOOT identity differs from selected ELF: {line}")
            self.reboots += 1
            self.heart = {}
            if self.first:
                self.first_epochs.append(dict(self.first))
                self.first.clear()
        elif line.startswith("FIRST "):
            self.first[f["device"]] = f["t"]
        elif line.startswith("ACK t="):
            self.acks.append(record(line))
        elif line.startswith("S "):
            self.statuses += 1
        elif line.startswith("END export "):
            self.finished_exports.append(f)
        elif line.startswith("ERR "):
            self.refusals.append(line)
        elif line.startswith("MET "):
            if "task" in f:
                self.metrics.setdefault("tasks", {})[f["task"]] = f
            else:
                k = line.split()[1].partition("=")[0]
                self.metrics[k] = f
        self.counts[line.split(" ", 1)[0]] += 1

    def pump(self):
        if self.rate and time.monotonic() >= self.next_send:
            period = 1 / (self.rate * max(.35, self.sim_scale))
            now = time.monotonic()
            self.next_send = max(self.next_send + period, now + .25 * period)
            self.send("status")
        chunk = self.uart.read(self.uart.in_waiting or 1)
        if not chunk:
            return
        self.raw.write(chunk)
        self.input.extend(chunk)
        while (end := self.input.find(b"\n")) != -1:
            line = bytes(self.input[:end]).decode("ascii", errors="replace").strip()
            del self.input[:end + 1]
            if line.startswith('\x00') and line.lstrip('\x00').startswith('BOOT '):
                self.host.write(json.dumps({'reset_prefix_nul_bytes':len(line)-len(line.lstrip('\x00')),
                                            'known_mcu_ms':self.ms})+'\n')
                line = line.lstrip('\x00')
            if line:
                self.parse(line)
                self.lines.append(line)

    def until(self, pred, seconds=45):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            while self.lines:
                line = self.lines.popleft()
                if pred(line):
                    return line
            self.pump()
        raise TimeoutError(f"no matching UART record at MCU t={self.ms} ms")

    def prefix(self, prefix, seconds=45):
        return self.until(lambda line: line.startswith(prefix), seconds)

    def t(self, ms):
        while not self.heart or self.ms < ms:
            self.prefix("HEART ", 30)

    def ensure(self, pred, seconds=16):
        deadline = time.monotonic() + seconds
        while not self.heart or not pred(self.heart):
            if time.monotonic() >= deadline:
                raise TimeoutError(f"unexpected HEART {self.heart}")
            self.prefix("HEART ", seconds)

    def cmd(self, cmd, prefix):
        self.lines.clear()
        self.send(cmd)
        return self.prefix(prefix)

    def status(self):
        _, t, phase, net, target, fixed, flags, seq = self.cmd("status", "S ").split()
        return dict(zip(("t", "phase", "net", "target", "set", "flags", "seq"),
                        map(int, (t, phase, net, target, fixed, flags, seq))))

    def stim(self, s):
        return fields(self.cmd("@" + s, "ERR command"))["t"]

    def begin(self, zero=True):
        j = fields(self.prefix("JOURNAL ", 50))
        self.ensure(lambda h: h["stable"] == 1)
        if self.os_snapshot_at_ready:
            self.cmd("tasks", "OS end")
            self.os_snapshot_at_ready=False
        if zero:
            self.cmd("zero-metrics", "ACK zero-metrics")
        self.prefix("HEART ")
        return j["seq"], self.ms

    def fill(self):
        self.cmd("tare", "ACK tare")
        self.cmd("portion", "ACK portion")
        self.stim("m210")

    def settled_fill(self):
        start = self.ms
        self.t(start + 2200)
        for _ in range(8):
            status = self.status()
            if status["phase"] == 3 and status["flags"] & 16 and status["net"] == 500000:
                return
            self.prefix("HEART ")
        raise AssertionError(f"never settled at 500 g: {status}")

    def during(self, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.pump()

    def commit(self, outcome="ACCEPTED", manual=False):
        r = record(self.cmd("reject" if manual else "accept", "ACK t="))
        if r["result"] != outcome:
            raise AssertionError(r)
        return r

    def export(self):
        self.cmd("export", "BEGIN export")
        result = []
        while True:
            line = self.until(lambda s: s.startswith(("REC ", "END export ")))
            if line.startswith("END"):
                if fields(line)["n"] != len(result):
                    raise AssertionError("export count mismatch")
                return result
            result.append(record(line))


def nominal(run, length, warmup=False):
    first, start = run.begin()
    if first and not warmup:
        raise AssertionError("nominal run needs a clean card")
    first_heart = len(run.hearts) - 1
    boot = run.reboots
    n = 32 if warmup else length // 60000
    if not warmup:
        run.next_status = start + 10000
    if length >= 3600000:
        run.progress = (start, time.monotonic(), length)
    for cycle in range(n):
        if not warmup:
            epoch = start + cycle * 60000
            run.t(epoch + 10000)
        run.ensure(lambda h: h["stable"] == 1 and h["phase"] in (0, 1))
        run.fill()
        if not warmup:
            run.t(epoch + 25000)
        run.settled_fill()
        row = run.commit()
        if row["seq"] != first + cycle + 1 or row["target"] != 500 or row["net"] != 500000:
            raise AssertionError(f"nominal commit differs from input: {row}")
        run.stim("m0")
    if not warmup:
        run.t(start + length + 250)
    run.ensure(lambda h: h["phase"] == 1)
    run.next_status = None
    end = run.ms
    records = run.export()
    expected = first + n
    if [r["seq"] for r in records] != list(range(max(1, expected - 31), expected + 1)):
        raise AssertionError("journal sequence missing/duplicated")
    if not warmup:
        samples = run.hearts[first_heart:]
        gaps = [b[0] - a[0] for a, b in zip(samples, samples[1:])]
        if run.reboots != boot or not gaps or min(gaps) <= 0 or max(gaps) > 1550 or end - start < length:
            raise AssertionError(f"discontinuous run or wrong duration; gaps={min(gaps, default=0)}..{max(gaps, default=0)}")
        if any(not 0 <= (b[1] - a[1]) % 2**32 - gap * 1000 + 3000 <= 6000
               for a, b, gap in zip(samples, samples[1:], gaps)):
            raise AssertionError("SysTick microsecond extension disagrees with HAL milliseconds")
        if len({h[2] for h in samples}) != 1:
            raise AssertionError("heap break changed during nominal run")
        errs = [line for line in run.refusals if not line.startswith("ERR command ")]
        if errs:
            raise AssertionError(f"unexpected nominal errors: {errs[:10]}")
    return {"start_mcu_ms": start, "end_mcu_ms": end, "duration_mcu_ms": end-start,
            "final_seq": expected, "commits": len(run.acks), "records": records,
            "heartbeats": len(run.hearts) - first_heart,
            "max_heartbeat_gap_ms": max((b[0] - a[0] for a, b in zip(run.hearts[first_heart:], run.hearts[first_heart+1:])), default=0)}


def idle(run, length):
    _, start = run.begin()
    run.t(start + length)
    return {"start_mcu_ms": start, "end_mcu_ms": run.ms, "duration_mcu_ms": run.ms-start, "final_seq": 0}


def stress(run, n, minimum_ms=205000):
    first, start = run.begin()
    if first < 32:
        raise AssertionError("S3 needs 32 actual prefill commits")
    rnd = random.Random(731)
    run.rate = 10
    run.next_export = run.ms + 1000
    for i in range(n):
        run.ensure(lambda h: h["stable"] == 1 and h["phase"] == 1)
        run.fill()
        run.settled_fill()
        run.stim(f"e{rnd.randrange(1500, 30000)}")
        burst = "\n".join(["status"] * (30 if i == 1 else 1))
        r = record(run.cmd("export\naccept\n" + burst, "ACK t="))
        assert r["result"] == "ACCEPTED", r
        if r["seq"] != first+i+1:
            raise AssertionError(f"wrong S3 seq {r}")
        run.stim("m0")
    run.ensure(lambda h: h["stable"] == 1 and h["phase"] == 1)
    run.t(max(start + minimum_ms, run.ms+2000))
    run.rate = 0
    run.next_export = None
    run.t(run.ms + 1000)
    return {"start_mcu_ms": start, "end_mcu_ms": run.ms, "duration_mcu_ms": run.ms-start,
            "final_seq": first + n, "commits": len(run.acks), "export_completions": run.finished_exports}


def experiments(run):
    first, start = run.begin()
    s = run.status()
    if not (s["flags"] & 0x10 and s["target"] == 500):
        raise AssertionError(s)
    run.cmd("tare", "ACK tare")
    run.stim("m105")
    run.t(run.ms + 3500)
    assert run.status()["net"] == 250000
    run.cmd("tare", "ACK tare")
    run.stim("m0")
    run.t(run.ms + 2500)
    assert run.status()["net"] == -250000
    run.cmd("tare", "ACK tare")
    run.cmd("portion", "ACK portion")
    for raw, mg in ((105,250000), (210,500000), (420,1000000)):
        run.stim(f"m{raw}")
        run.t(run.ms + 2200)
        assert run.status()["net"] == mg
    for a, expected in ((0, 100), (4095, 1000), (1820, 500)):
        run.stim(f"a{a}")
        run.t(run.ms + 3300)
        s = run.status()
        assert s["target"] == expected and s["set"] == 500, s
    run.stim("m210")
    run.ensure(lambda h: h["stable"] == 1)
    for val in ("x-3000", "x3000", "y3000", "z13000", "g-2000", "j2000", "k-2000"):
        run.stim(val)
        run.t(run.ms + 1000)
        assert not run.status()["flags"] & 0x10
        run.cmd("accept", "ERR unstable")
        run.stim(val[:1] + ("16384" if val.startswith("z") else "0"))
        run.ensure(lambda h: h["stable"] == 1)
    for x, bit in (("s", 2), ("h", 1), ("i", 2)):
        timings = {}
        for value, name in ((1, "invalidated"), (0, "recovered")):
            start_ms = run.stim(f"{x}{value}")
            while True:
                result = run.status()
                elapsed = result["t"] - start_ms
                if elapsed > 1500:
                    raise AssertionError(f"late sensor {x} {name}: {elapsed} ms, {result}")
                if bool(result["flags"] & bit) == (value == 0):
                    timings[name] = elapsed
                    assert not result["flags"] & 16, result
                    break
                run.during(.05 / max(.35, run.sim_scale))
        run.host.write(json.dumps({"fault": x, "observed_upper_ms": timings}) + "\n")
        run.ensure(lambda h: h["stable"] == 1)
    run.cmd("garbage", "ERR command")
    run.cmd("a"*64, "ERR length")
    run.cmd("accept\rX", "ERR ascii")
    run.commit()
    run.cmd("accept", "ERR state")
    run.stim("m0")
    run.during(.40 / max(.35, run.sim_scale))
    run.stim("m210")
    run.t(run.ms+1500)
    assert run.status()["phase"] == 5
    run.stim("m0")
    run.ensure(lambda h: h["stable"] == 1 and h["phase"] == 1)
    for raw, verdict in ((205, "TOLERANCE"), (206, "ACCEPTED"), (214, "ACCEPTED"), (215, "TOLERANCE")):
        run.cmd("portion", "ACK portion")
        run.stim(f"m{raw}")
        run.t(run.ms + 2400)
        run.ensure(lambda h: h["phase"] == 3 and h["stable"] == 1)
        row = run.commit(verdict)
        assert row["net"] == raw * 5000000 // 2100, row
        run.stim("m0")
        run.ensure(lambda h: h["phase"] == 1 and h["stable"] == 1)
    for hz in (1, 5, 10, 20, 50, 100):
        run.host.write(json.dumps({"rate_hz": hz, "known_mcu_ms": run.ms})+"\n")
        run.cmd("zero-metrics", "ACK zero-metrics")
        run.rate = hz
        run.t(run.ms + 6500)
        run.rate = 0
        run.t(run.ms + 1000)
        run.cmd("metrics", "MET end")
    run.cmd("zero-metrics", "ACK zero-metrics")
    run.lines.clear()
    run.send("\n".join(["status"]*30))
    run.t(run.ms + 2000)
    run.send("\n".join(["status"]*100))
    run.t(run.ms + 2000)
    run.cmd("metrics", "MET end")
    run.cmd("portion", "ACK portion")
    manual = run.commit("OPERATOR", manual=True)
    run.ensure(lambda h: h["seq"] == manual["seq"] and h["phase"] == 1 and h["stable"] == 1)
    run.fill()
    run.settled_fill()
    run.cmd("arm-cut", "ACK arm-cut")
    run.cmd("accept", "CUT ")
    run.prefix("BOOT ", 15)
    end = fields(run.prefix("JOURNAL ", 30))
    assert end["seq"] in (manual["seq"], manual["seq"]+1), end
    assert run.status()["phase"] == 5
    run.stim("m0")
    run.ensure(lambda h: h["phase"] == 1)
    return {"start_mcu_ms": start, "final_seq": end["seq"], "commits": len(run.acks),
            "restart_preserved": end["seq"], "records": run.export()}


def stop_and_wait(dest, manual):
    (dest / "sim-stop").touch()
    if manual:
        print("Stop Wokwi, wait for VCD/SD writeback, then create sim-stopped in the run directory.", flush=True)
    deadline = time.monotonic() + (180 if manual else 75)
    while time.monotonic() < deadline:
        if manual and (dest / "sim-stopped").is_file():
            return
        try:
            data = json.loads((dest / "sim-status.json").read_text())
            if data.get("stopped"):
                return
        except (ValueError, FileNotFoundError):
            pass
        time.sleep(.5)
    raise TimeoutError("owned simulation did not acknowledge stop")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dest", type=Path)
    parser.add_argument("mode", choices=["s1", "s2", "rehearsal", "s3", "uart-vcd", "warmup", "cases"])
    parser.add_argument("--seconds", type=int)
    parser.add_argument("--manual-stop", action="store_true", help="wait for sim-stopped instead of the private launcher")
    args = parser.parse_args()
    dest = args.dest.resolve()
    cfg = json.loads((dest / "inputs.json").read_text())
    result = {"mode": args.mode, "input": cfg}
    path = dest / ("S2.result.json" if args.mode == "s2" else args.mode + ".result.json")
    run = None
    error = None
    try:
        run = Run(cfg, dest)
        if cfg.get("rtos"):
            run.prefix("HEART ",30)
            if not cfg.get("os_snapshot_at_ready"):
                run.cmd("tasks","OS end")
        if args.mode in ("s2", "rehearsal", "warmup"):
            n = args.seconds or (3600 if args.mode == "s2" else 240)
            result.update(nominal(run, n * 1000, args.mode == "warmup"))
        elif args.mode == "s1":
            result.update(idle(run, (args.seconds or 120) * 1000))
        elif args.mode == "s3":
            result.update(stress(run, 32))
        elif args.mode == "uart-vcd":
            result.update(stress(run, 3, 19000))
        else:
            result.update(experiments(run))
        run.cmd("metrics", "MET end")
        # Preserve all observed data even if measurement diagnostics reject it.
        result.update(metrics=run.metrics, boots=run.reboots, first_valid_ms=run.first,
                      first_valid_previous=run.first_epochs, output_lines=dict(run.counts),
                      status_replies=run.statuses)
        main_window = run.metrics["t"]
        if main_window.get("clock_back_us", 0) > 1000 or any(
            row["pmax"] > 2_000_000 or row["max"] > 2_000_000
            for row in run.metrics["tasks"].values()
        ):
            if cfg.get('timing_reference') == 'VCD+HALms':
                result['measurement_limitations'] = [
                    {'instrument':'legacy internal fine clock', 'valid_for_fine_comparison':False,
                     'clock_back_us':main_window.get('clock_back_us',0),
                     'method':'VCD is primary for fine intervals;HAL milliseconds for scenario duration'}]
            else:
                raise AssertionError("timer metric outside plausible range")
        if cfg.get("rtos"):
            run.cmd("tasks","OS end")
            if len(run.os_snapshots)!=2:
                raise AssertionError("missing OS snapshots")
            before,after=run.os_snapshots
            for key in ("free","min"):
                if before["header"][key]!=after["header"][key]:
                    raise AssertionError(f"RTOS heap changed during scenario:{key}")
            result["os_snapshots"]=run.os_snapshots
        result.update(metrics=run.metrics, boots=run.reboots, first_valid_ms=run.first,
                      first_valid_previous=run.first_epochs, output_lines=dict(run.counts),
                      status_replies=run.statuses)
    except (Exception, KeyboardInterrupt) as exc:
        error = f"{type(exc).__name__}: {exc}"
        result["traceback"] = traceback.format_exc()
        if cfg.get("gdb_port") and isinstance(exc, TimeoutError):
            try:
                diagnostic = subprocess.run(
                    ["lldb", "--batch", "-o", f'gdb-remote {cfg["gdb_port"]}', "-o", "register read",
                     "-o", "p uwTick", "-o", "p last_clock", "-o", "memory read -fx -c 4 0x40000400",
                     "-o", "bt", "-o", "detach", str(dest/"firmware.elf")],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=12, check=False)
                (dest/"stall-gdb.log").write_bytes(diagnostic.stdout)
            except (OSError, subprocess.TimeoutExpired):
                pass
    finally:
        if run:
            result["last_heart"] = run.heart
            result["observed_commits"] = len(run.acks)
            result.setdefault('metrics',run.metrics)
            result.setdefault('boots',run.reboots)
            result.setdefault('first_valid_ms',run.first)
            run.close()
        try:
            stop_and_wait(dest, args.manual_stop)
            if error is None:
                if cfg["vcd_channels"] and not (dest / "capture.vcd").is_file():
                    raise AssertionError("VCD missing at stop")
                result["card_crc"] = check_card(dest / "card.img", result["final_seq"])
                if "records" in result and {str(r["seq"]): r["crc"] for r in result["records"]} != result["card_crc"]:
                    raise AssertionError("exported CRCs disagree with the saved SD image")
                result["sha256"] = {name: hashlib.sha256((dest / name).read_bytes()).hexdigest()
                                    for name in ("firmware.elf", "uart.raw", "host.jsonl", "card.img")}
                if result["sha256"]["firmware.elf"] != cfg["sha256"]["firmware.elf"]:
                    raise AssertionError("measured ELF changed")
        except (Exception, KeyboardInterrupt) as exc:
            error = (error + "; " if error else "") + f"{type(exc).__name__}: {exc}"
        result["status"] = "failed" if error else "verified"
        if error:
            result["error"] = error
        tmp = path.with_suffix(".tmp")
        tmp.write_text(json.dumps(result, indent=2) + "\n")
        tmp.replace(path)
        if (dest / "sim-status.json").is_file() and (dest / "uart.raw").is_file():
            # Preserve raw evidence before allowing the private launcher to close its window.
            with (dest / "uart.raw").open("rb") as raw:
                raw.read(64)
            if (dest / "capture.vcd").is_file():
                with (dest / "capture.vcd").open("rb") as capture:
                    if b"$version" not in capture.read(200):
                        raise AssertionError("saved VCD is unreadable")
            (dest / "sim-close").touch()
        elif (dest / "sim-status.json").is_file():
            # A failed connection does not leave an owned, completed window open.
            (dest / "sim-close").touch()
        print(path, result["status"], error or "", flush=True)
    if error:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
