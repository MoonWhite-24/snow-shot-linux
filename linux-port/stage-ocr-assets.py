#!/usr/bin/env python3
"""Stage the bundled OCR runtime assets for the Linux build.

The Linux OCR worker is a native executable, so its size and SHA-256 must be
written into the bundled asset manifest at build time. Models are copied from
the source asset directory and marked complete so the runtime can validate the
offline installation without re-hashing every model on startup.

Usage:
    stage-ocr-assets.py --source <assets/ocr> --worker <snow-ocr-process> \
                        --dest <destination assets/ocr>
"""

import argparse
import hashlib
import json
import platform
import shutil
import sys
from pathlib import Path


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--worker", required=True, type=Path)
    parser.add_argument("--dest", required=True, type=Path)
    args = parser.parse_args()

    template = args.source / "asset-manifest.json"
    models = args.source / "models"
    if not template.is_file():
        print(f"missing OCR manifest template: {template}", file=sys.stderr)
        return 1
    if not args.worker.is_file():
        print(f"missing OCR worker: {args.worker}", file=sys.stderr)
        return 1

    manifest = json.loads(template.read_text(encoding="utf-8"))
    runtime = manifest.setdefault("runtime", {})
    machine = platform.machine().lower()
    runtime["platform"] = "linux-arm64" if machine in ("aarch64", "arm64") else "linux-x64"
    runtime["executable"] = "snow-ocr-process"
    runtime["delivery"] = "bundled"
    runtime["files"] = [
        {
            "name": "snow-ocr-process",
            "size": args.worker.stat().st_size,
            "sha256": sha256(args.worker),
        }
    ]

    dest_models = args.dest / "models"
    if dest_models.exists():
        shutil.rmtree(dest_models)
    if models.is_dir():
        shutil.copytree(models, dest_models)

    markers = {}
    for model in manifest.get("models", []):
        model_id = model.get("id")
        if model_id and (dest_models / model_id).is_dir():
            markers[model_id] = dest_models / model_id / ".complete.json"
    paragraph = manifest.get("paragraph_model") or {}
    paragraph_id = paragraph.get("id")
    if paragraph_id and (dest_models / paragraph_id).is_dir():
        markers[paragraph_id] = dest_models / paragraph_id / ".complete.json"
    for model_id, marker in markers.items():
        marker.write_text(
            json.dumps({"schema": 1, "component": model_id}, separators=(",", ":")),
            encoding="utf-8",
        )

    args.dest.mkdir(parents=True, exist_ok=True)
    (args.dest / "asset-manifest.json").write_text(
        json.dumps(manifest, indent=2), encoding="utf-8"
    )
    print(f"staged OCR assets in {args.dest} ({len(markers)} model set(s))")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
