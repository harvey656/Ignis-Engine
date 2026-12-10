#!/usr/bin/env python3
"""Writes ignis-manifest.json for a release: one entry per engine archive with its size and SHA-256. The launcher downloads this file first and refuses an
archive whose checksum differs.

  make_manifest.py --version 0.0.1 --dir dist [--notes NOTES.md] [--out dist/ignis-manifest.json]

Archives are recognised by name: ignis-<version>-<platform>.zip / .tar.gz, platform = windows-x64 | linux-x64."""
import argparse, datetime, hashlib, json, os, re, sys

PLATFORMS = ("windows-x64", "linux-x64")

def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", required=True)
    ap.add_argument("--dir", required=True)
    ap.add_argument("--notes", default="")
    ap.add_argument("--out", default="")
    a = ap.parse_args()
    if not re.fullmatch(r"\d+\.\d+\.\d+", a.version):
        sys.exit(f"bad version {a.version!r}")
    archives = []
    for name in sorted(os.listdir(a.dir)):
        m = re.fullmatch(r"ignis-(\d+\.\d+\.\d+)-(" + "|".join(PLATFORMS) + r")\.(zip|tar\.gz)", name)
        if not m:
            continue
        if m.group(1) != a.version:
            sys.exit(f"{name}: version does not match {a.version}")
        path = os.path.join(a.dir, name)
        archives.append({"platform": m.group(2), "file": name, "size": os.path.getsize(path), "sha256": sha256(path)})
    if not archives:
        sys.exit("no engine archives found in " + a.dir)
    notes = open(a.notes, encoding="utf-8").read() if a.notes else ""
    manifest = {"format": "ignis-manifest", "version": 1, "engine": a.version,
                "date": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "notes": notes, "archives": archives}
    out = a.out or os.path.join(a.dir, "ignis-manifest.json")
    with open(out, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")
    print(f"wrote {out}: " + ", ".join(f"{x['platform']} {x['size']} bytes" for x in archives))

main()
