#!/usr/bin/env python3
"""Check tolerance, sustained UART, and an interrupted write on the proven Lab 3 ELF."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import time
import traceback

from lab3_collect import Run, check_card, fields, record, stop_and_wait


def wait_state(run, predicate, label):
    deadline = time.monotonic() + 17
    while True:
        s = run.status()
        if predicate(s):
            return s
        if time.monotonic() >= deadline:
            raise AssertionError(f"{label}: {s}")
        run.during(.2 / max(.35, run.sim_scale))


def ready(run, seq):
    wait_state(run, lambda s: s["seq"] == seq and s["phase"] == 1 and s["flags"] & 16, "ready")


def finish(run, raw, seq, expected):
    run.cmd("portion", "ACK portion")
    run.stim(f"m{raw}")
    expected_mass = raw * 5000000 // 2100
    wait_state(run, lambda s: s["phase"] == 3 and s["flags"] & 16 and
               s["net"] == expected_mass, "stable weighted portion")
    row = run.commit(expected)
    assert row["seq"] == seq and row["net"] == expected_mass and row["target"] == 500, row
    run.cmd("accept", "ERR state")
    return row


def sweeps(run):
    for hz in (1, 5, 10, 20, 50, 100):
        run.host.write(json.dumps({"rate_hz": hz, "known_mcu_ms": run.ms})+"\n")
        run.cmd("zero-metrics", "ACK zero-metrics")
        run.rate = hz
        run.t(run.ms + 6500)
        run.rate = 0
        run.t(run.ms + 1000)
        run.cmd("metrics", "MET end")
    run.cmd("zero-metrics", "ACK zero-metrics")
    before = run.statuses
    run.send("\n".join(["status"]*30))
    run.t(run.ms + 2000)
    assert run.statuses - before == 30, (before, run.statuses)
    run.send("\n".join(["status"]*100))
    run.t(run.ms + 2000)
    run.cmd("metrics", "MET end")
    assert run.metrics["t"]["rx_lost"] or run.metrics["t"]["rx_error"], "deliberate flood did not overflow"
    s = run.status()
    assert s["phase"] == 1 and s["flags"] & 32


def exercise(run):
    start_seq, start = run.begin()
    assert start_seq == 0
    run.cmd("tare", "ACK tare")
    for i, (raw, expected) in enumerate(((210, "ACCEPTED"), (205, "TOLERANCE"),
                                        (206, "ACCEPTED"), (214, "ACCEPTED"), (215, "TOLERANCE")), 1):
        finish(run, raw, i, expected)
        if i == 1:
            run.stim("m0")
            run.during(.42 / max(.35, run.sim_scale))
            run.stim("m210")
            run.during(.4 / max(.35, run.sim_scale))
            assert run.status()["phase"] == 5, "brief unloading released the next portion"
        run.stim("m0")
        ready(run, i)
    sweeps(run)
    run.cmd("portion", "ACK portion")
    manual = run.commit("OPERATOR", manual=True)
    assert manual["seq"] == 6 and manual["net"] == 0
    ready(run, manual["seq"])
    run.cmd("portion", "ACK portion")
    run.stim("m210")
    wait_state(run, lambda s: s["phase"] == 3 and s["net"] == 500000 and s["flags"] & 16,
               "stable before interrupted write")
    run.cmd("arm-cut", "ACK arm-cut")
    cut = fields(run.cmd("accept", "CUT "))
    assert cut["seq"] == 7 and cut["exchange"] == 96
    run.prefix("BOOT ", 15)
    restored = fields(run.prefix("JOURNAL ", 30))
    assert restored["seq"] in (6, 7), restored
    assert run.status()["phase"] == 5
    run.stim("m0")
    ready(run, restored['seq'])
    return {"start_mcu_ms": start, "commits": len(run.acks), "final_seq": restored['seq'],
            "restart_preserved": restored["seq"], "cut": cut, "records": run.export()}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("dest", type=Path)
    p.add_argument("--manual-stop", action="store_true")
    a = p.parse_args()
    dest = a.dest.resolve()
    cfg = json.loads((dest/"inputs.json").read_text())
    m = {"mode": "cases-tail", "input": cfg}
    run = None
    err = None
    try:
        run = Run(cfg, dest)
        m.update(exercise(run))
        run.cmd("metrics", "MET end")
        m.update(metrics=run.metrics, boots=run.reboots, first_valid_ms=run.first,
                 first_valid_previous=run.first_epochs, output_lines=dict(run.counts),
                 status_replies=run.statuses)
    except (Exception, KeyboardInterrupt) as e:
        err = f"{type(e).__name__}: {e}"
        m["traceback"] = traceback.format_exc()
    finally:
        if run:
            m["last_heart"] = run.heart
            m["observed_commits"] = len(run.acks)
            run.close()
        try:
            stop_and_wait(dest, a.manual_stop)
            if err is None:
                with (dest/"capture.vcd").open("rb") as cap:
                    assert b"$version" in cap.read(200)
                m["card_crc"] = check_card(dest/"card.img", m["final_seq"])
                assert {str(r["seq"]): r["crc"] for r in m["records"]} == m["card_crc"]
                m["sha256"] = {k: hashlib.sha256((dest/k).read_bytes()).hexdigest()
                               for k in ("uart.raw", "host.jsonl", "card.img", "firmware.elf")}
        except Exception as e:
            err = (err+"; " if err else "") + f"{type(e).__name__}: {e}"
        m["status"] = "failed" if err else "verified"
        if err:
            m["error"] = err
        path = dest/"cases.result.json"
        tmp = path.with_suffix(".tmp")
        tmp.write_text(json.dumps(m, indent=2)+"\n")
        tmp.replace(path)
        if not a.manual_stop and (dest/"sim-status.json").is_file():
            (dest/"sim-close").touch()
        print(path, m["status"], err or "", flush=True)
    if err:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
