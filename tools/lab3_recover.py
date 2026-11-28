#!/usr/bin/env python3
"""Cold-start on the measured card with one deliberately corrupted payload bit."""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import traceback

from lab3_collect import Run, check_card, fields, stop_and_wait
from lab3_followup import ready


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("dest",type=Path)
    p.add_argument("--manual-stop", action="store_true")
    a=p.parse_args()
    d=a.dest.resolve()
    cfg=json.loads((d/"inputs.json").read_text())
    expected=int(cfg.get("recovery_expected_seq",6))
    err=None
    run=None
    m={"mode":"corrupt-card-recovery","input":cfg}
    try:
        run=Run(cfg,d)
        run.prefix("HEART ", 30)
        run.stim("m210")
        journal=fields(run.prefix("JOURNAL ",25))
        s=run.status()
        assert journal["seq"]==expected and s["phase"]==5 and s["seq"]==expected and s["net"]==500000,(journal,s)
        run.cmd("accept","ERR state")
        records=run.export()
        assert [r["seq"] for r in records]==list(range(max(1,expected-31),expected+1)),records
        run.stim("m0")
        ready(run,expected)
        run.cmd("metrics","MET end")
        m.update(first_valid_ms=run.first, metrics=run.metrics, final_seq=expected, restart_preserved=expected,
                 records=records, recovered_status=s, boots=run.reboots)
    except (Exception,KeyboardInterrupt) as e:
        err=f"{type(e).__name__}: {e}"
        m["traceback"]=traceback.format_exc()
    finally:
        if run: run.close()
        try:
            stop_and_wait(d,a.manual_stop)
            if not err:
                with (d/"capture.vcd").open("rb") as f:
                    assert b"$version" in f.read(200)
                m["card_crc"]=check_card(d/"card.img",expected)
                assert {str(r["seq"]):r["crc"] for r in m["records"]}==m["card_crc"]
                m["sha256"]={k:hashlib.sha256((d/k).read_bytes()).hexdigest()
                             for k in ("uart.raw","host.jsonl","card.img","firmware.elf")}
        except (Exception,KeyboardInterrupt) as e:
            err=(err+"; " if err else "")+f"{type(e).__name__}: {e}"
        m["status"]="failed" if err else "verified"
        if err: m["error"]=err
        tmp=d/"cases.result.tmp"
        tmp.write_text(json.dumps(m,indent=2)+"\n")
        tmp.replace(d/"cases.result.json")
        if not a.manual_stop and (d/"sim-status.json").is_file():
            (d/"sim-close").touch()
        print(d/"cases.result.json",m["status"],err or "",flush=True)
    if err: raise SystemExit(1)


if __name__=="__main__": main()
