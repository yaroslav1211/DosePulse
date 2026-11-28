#!/usr/bin/env python3
"""Prepare a fresh Wokwi directory with an immutable firmware copy and disposable SD."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
HEADER = "https://wokwi.com/api/chips/wokwi-api.h"
CHANNELS = ["PA3", "PA7", "PA6", "PA9", "PB0", "PA2", "PA4", "PA10"]


def add(d, a, b):
    d["connections"].append([a, b, "green", []])


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("dest", type=Path)
    cli.add_argument("--port", type=int, required=True)
    cli.add_argument("--expected-build-id",default="",help="required BOOT firmware identity")
    cli.add_argument("--rtos",action="store_true",help="collect additional OS/task/heap snapshots")
    cli.add_argument("--binary-dir",type=Path,help="immutable selected ELF/HEX/map directory")
    cli.add_argument("--os-trace",action="store_true",help="second analyzer for tick/switch chronology")
    cli.add_argument("--gdb-port", type=int, default=0)
    cli.add_argument("--stock", action="store_true")
    cli.add_argument("--boot-delay-ms", type=int, default=0)
    cli.add_argument("--image", type=Path)
    cli.add_argument("--chip-header", type=Path, help="local Wokwi C API header for reproducible offline use")
    cli.add_argument("--event-channel", action="store_true", help="D3 records the fixture stimulus marker")
    cli.add_argument("--capture-plan", choices=("full", "motion", "continuity"), default="full")
    cli.add_argument("--no-vcd", action="store_true")
    args = cli.parse_args()
    if not (1024 <= args.port <= 65535):
        cli.error("invalid RFC2217 port")
    if args.stock and (args.boot_delay_ms or args.event_channel):
        cli.error("delayed sensors require the stimulus fixture")
    if args.capture_plan == "motion" and not args.event_channel:
        cli.error("motion capture needs --event-channel")
    dst = args.dest.resolve()
    dst.mkdir(parents=True, exist_ok=False)
    hashes = {}
    for name in ("firmware.elf", "firmware.hex", "firmware.map"):
        p = dst / name
        shutil.copyfile((args.binary_dir or ROOT / "firmware/build") / name, p)
        hashes[name] = hashlib.sha256(p.read_bytes()).hexdigest()
    image = dst / "card.img"
    if args.image:
        shutil.copyfile(args.image, image)
    else:
        with image.open("wb") as f:
            f.truncate(8 * 1024 * 1024)
    hashes["initial_card"] = hashlib.sha256(image.read_bytes()).hexdigest()
    d = json.loads((ROOT / "diagram.json").read_text())
    drop = set() if args.stock else {"scale", "imu", "target"}
    if args.no_vcd:
        drop.add("logic")
    d["parts"] = [part for part in d["parts"] if part["id"] not in drop]
    for part in d['parts']:
        if part['type'] == 'wokwi-logic-analyzer':
            part.setdefault('attrs', {})['bufferSize'] = '10000000'
    d["connections"] = [c for c in d["connections"]
                        if not any(pin.split(":")[0] in drop for pin in c[:2])
                        and not any(pin.startswith("logic:D") for pin in c[:2])]
    channels = ["nucleo:" + pin for pin in CHANNELS]
    if args.event_channel:
        channels[3] = "stim:EVENT"
    if args.capture_plan != "full":
        keep = {2, 3, 6, 7} if args.capture_plan == "motion" else {2, 3, 4, 6}
        channels = [pin if i in keep else None for i, pin in enumerate(channels)]
    if not args.no_vcd:
        for i, pin in enumerate(channels):
            if pin:
                add(d, pin, f"logic:D{i}")
    if not args.stock:
        d["parts"].append({"type": "chip-dose-stimulus", "id": "stim", "top": -100,
                           "left": -250, "attrs": {"bootDelayMs": str(args.boot_delay_ms)}})
        for pin, wire in {"DT": "PA1", "SCK": "PA8", "SCL": "PB8", "SDA": "PB9", "CLAMP": "PB9",
                          "DAC": "PA0", "HOST": "PA3", "SDCS": "PA4", "GND": "GND.1"}.items():
            add(d, "stim:" + pin, "nucleo:" + wire)
        header = dst / "wokwi-api.h"
        if args.chip_header:
            shutil.copyfile(args.chip_header, header)
        else:
            subprocess.run(["curl", "--fail", "--silent", "--show-error", "--max-time", "15",
                            HEADER, "-o", str(header)], check=True)
        hashes["chip_header"] = hashlib.sha256(header.read_bytes()).hexdigest()
        sdk = Path(os.environ.get("WASI_SDK_PATH", Path.home() / ".wokwi/wasi-sdk"))
        stem = "dose-stimulus.chip"
        shutil.copyfile(ROOT / "sim" / (stem + ".json"), dst / (stem + ".json"))
        subprocess.run([str(sdk / "bin/clang"), "--target=wasm32-unknown-wasi", "-O2",
                        "-isystem", str(dst), "-nostartfiles", "-Wall", "-Wextra", "-Werror",
                        "-Wl,--import-memory", "-Wl,--export-table", "-Wl,--no-entry",
                        "-o", str(dst / (stem + ".wasm")), str(ROOT / "sim/dose-stimulus.c")], check=True)
        hashes["fixture"] = hashlib.sha256((dst / (stem + ".wasm")).read_bytes()).hexdigest()
    if args.os_trace:
        d["parts"].append({"type":"wokwi-logic-analyzer","id":"oslogic","top":300,"left":400,"attrs":{"bufferSize":"10000000"}})
        for i,pin in enumerate(["PB1","PB2","PA6","PA4"]):add(d,"nucleo:"+pin,f"oslogic:D{i}")
    (dst / "diagram.json").write_text(json.dumps(d, ensure_ascii=False, indent=2) + "\n")
    conf = f"""[wokwi]
version = 1
firmware = 'firmware.hex'
elf = 'firmware.elf'
rfc2217ServerPort = {args.port}
"""
    if args.gdb_port:
        conf += f"gdbServerPort = {args.gdb_port}\n"
    if not args.no_vcd:
        conf += "vcdFile = 'capture.vcd'\n"
    conf += """
[[sdcard]]
part = 'sd'
image = 'card.img'
size = '8M'
writeback = true
"""
    if not args.stock:
        conf += """
[[chip]]
name = 'dose-stimulus'
binary = 'dose-stimulus.chip.wasm'
"""
    (dst / "wokwi.toml").write_text(conf)
    (dst / "inputs.json").write_text(json.dumps(
        {"expected_build_id":args.expected_build_id,"rtos":args.rtos,"port": args.port, "gdb_port": args.gdb_port, "fixture": not args.stock, "boot_delay_ms": args.boot_delay_ms,
         "vcd_channels": [] if args.no_vcd else channels, "capture_plan": args.capture_plan, "sha256": hashes}, indent=2) + "\n")
    print(dst)


if __name__ == "__main__":
    main()
