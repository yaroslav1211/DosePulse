#!/usr/bin/env python3
"""Hash the exact target build inputs used for the boot banner."""
from hashlib import sha256
from pathlib import Path

root = Path(__file__).resolve().parents[1]
firmware = root / "firmware"
paths = [p for p in firmware.rglob("*") if p.is_file() and "build" not in p.parts
         and p.suffix in (".c", ".h", ".ld", ".s", ".S")]
paths.append(firmware / "Makefile")
manifest = "".join(f"{sha256(p.read_bytes()).hexdigest()}  {p.relative_to(root).as_posix()}\n"
                   for p in sorted(paths))
out = root / "docs/evidence/lab3"
out.mkdir(parents=True, exist_ok=True)
(out / "source.sha256").write_text(manifest)
identity = sha256(manifest.encode()).hexdigest()[:16]
(out / "source-id.txt").write_text(identity + "\n")
print(identity)
