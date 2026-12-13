#!/usr/bin/env python3
"""Writes ignis-launcher-manifest.json for a launcher release: the launcher's version and, per platform, the installer with its size and SHA-256. The launcher's
updater downloads this file first and refuses an installer whose checksum differs. Launcher releases are tagged launcher-vX.Y.Z and are independent of engine releases.

  make_launcher_manifest.py --version 0.1.0 --dir dist [--notes NOTES.md] [--out dist/ignis-launcher-manifest.json]

Files are recognised by name: ignis-launcher-<version>-windows-x64-setup.exe (installer) and ignis-launcher-<version>-linux-x64.tar.gz (tarball)."""
import argparse, datetime, hashlib, json, os, re, sys

KINDS = (("windows-x64", "installer", r"ignis-launcher-(\d+\.\d+\.\d+)-windows-x64-setup\.exe"),
         ("linux-x64", "tarball", r"ignis-launcher-(\d+\.\d+\.\d+)-linux-x64\.tar\.gz"))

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
    files = []
    for name in sorted(os.listdir(a.dir)):
        for platform, kind, pattern in KINDS:
            m = re.fullmatch(pattern, name)
            if not m:
                continue
            if m.group(1) != a.version:
                sys.exit(f"{name}: version does not match {a.version}")
            path = os.path.join(a.dir, name)
            files.append({"platform": platform, "kind": kind, "file": name, "size": os.path.getsize(path), "sha256": sha256(path)})
    if not files:
        sys.exit("no launcher installers found in " + a.dir)
    notes = open(a.notes, encoding="utf-8").read() if a.notes else ""
    manifest = {"format": "ignis-launcher-manifest", "version": 1, "launcher": a.version,
                "date": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "notes": notes, "files": files}
    out = a.out or os.path.join(a.dir, "ignis-launcher-manifest.json")
    with open(out, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")
    print(f"wrote {out}: " + ", ".join(f"{x['platform']} {x['size']} bytes" for x in files))

main()
