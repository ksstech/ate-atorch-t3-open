#!/usr/bin/env python3
"""Manual standalone Song-ID CLI for ATORCH T3 captured .wav files.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

IMPORTANT PRIVACY & NETWORK DISCLOSURE (verified against shazamio==0.9.0 /
shazamio-core==2.0.0 source code):
  - This tool is strictly MANUAL and standalone; t3-ble-gateway.py never
    imports, invokes, or uploads audio automatically.
  - When executed without --dry-run, shazamio==0.9.0 computes a compact
    acoustic fingerprint LOCALLY via shazamio_core==2.0.0
    (core_recognizer.recognize_path) and POSTs ONLY the JSON payload
    {timezone, signature: {uri, samplems}, timestamp, context: {}, geolocation: {}}
    over HTTPS to https://amp.shazam.com/discovery/v5/... .
  - No raw PCM/.wav audio bytes are uploaded; however, an acoustic fingerprint
    of the recording and request metadata (IP, User-Agent, timezone, timestamp)
    are sent to Shazam's public discovery endpoint.
"""
from __future__ import annotations

import argparse
import asyncio
import json
import pathlib
import sys
import wave


DEFAULT_WAV = "/var/lib/t3-audio/latest.wav"


def inspect_wav(path: pathlib.Path) -> dict:
    """Validate RIFF/WAVE readability and return basic metadata."""
    with wave.open(str(path), "rb") as wf:
        ch = wf.getnchannels()
        sw = wf.getsampwidth()
        sr = wf.getframerate()
        nf = wf.getnframes()
    dur = nf / float(sr) if sr > 0 else 0.0
    return {
        "path": str(path),
        "channels": ch,
        "sample_width_bytes": sw,
        "sample_rate_hz": sr,
        "frames": nf,
        "duration_sec": round(dur, 3),
    }


async def identify_wav(path: pathlib.Path) -> dict:
    from shazamio import Shazam

    shazam = Shazam()
    return await shazam.recognize(str(path))


def format_match(raw: dict) -> dict:
    track = raw.get("track") if isinstance(raw, dict) else None
    if not isinstance(track, dict):
        return {"matched": False}
    return {
        "matched": True,
        "title": track.get("title", ""),
        "artist": track.get("subtitle", ""),
        "shazam_key": track.get("key", ""),
        "url": track.get("url", ""),
    }


def build_parser() -> argparse.ArgumentParser:
    epilog = (
        "Privacy / Network Behavior (verified by source audit of shazamio==0.9.0 + "
        "shazamio-core==2.0.0):\n"
        "  - Computes a Shazam acoustic fingerprint locally in shazamio-core.\n"
        "  - POSTs ONLY the locally computed acoustic signature JSON (no raw .wav/PCM\n"
        "    bytes) to https://amp.shazam.com/discovery/v5/... .\n"
        "  - Strictly manual CLI; never invoked by t3-ble-gateway.service.\n"
    )
    ap = argparse.ArgumentParser(
        description="Manually identify a song from an ATORCH T3 captured .wav file using pinned shazamio.",
        epilog=epilog,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    ap.add_argument(
        "wav",
        nargs="?",
        default=DEFAULT_WAV,
        help=f"Path to captured RIFF .wav file (default: {DEFAULT_WAV})",
    )
    ap.add_argument(
        "--json",
        action="store_true",
        help="Emit machine-readable JSON result (includes wav metadata and match summary)",
    )
    ap.add_argument(
        "--raw",
        action="store_true",
        help="Include full raw Shazam API JSON response (implies --json)",
    )
    ap.add_argument(
        "--dry-run",
        action="store_true",
        help="Inspect .wav header locally without making any network request",
    )
    return ap


def main() -> int:
    args = build_parser().parse_args()
    wav_path = pathlib.Path(args.wav).expanduser()
    if not wav_path.exists():
        print(f"ERROR: WAV file not found: {wav_path}", file=sys.stderr)
        return 2
    try:
        meta = inspect_wav(wav_path)
    except Exception as exc:
        print(f"ERROR: Invalid WAV file {wav_path}: {exc}", file=sys.stderr)
        return 2

    if args.dry_run:
        if args.json or args.raw:
            print(json.dumps({"wav": meta, "dry_run": True}, indent=2))
        else:
            print(
                f"WAV OK: {meta['path']} | {meta['sample_rate_hz']} Hz, "
                f"{meta['channels']} ch, {meta['sample_width_bytes']*8}-bit, "
                f"{meta['duration_sec']:.3f} s ({meta['frames']} frames) [dry-run]"
            )
        return 0

    try:
        raw = asyncio.run(identify_wav(wav_path))
    except ImportError:
        print(
            "ERROR: shazamio is not installed in this Python environment.\n"
            "Install into a dedicated venv:\n"
            "  python3 -m venv /opt/t3-songid-venv\n"
            "  /opt/t3-songid-venv/bin/pip install -r gateway/pi/requirements-songid.txt",
            file=sys.stderr,
        )
        return 3
    except Exception as exc:
        print(f"ERROR: Shazam lookup failed: {exc}", file=sys.stderr)
        return 1

    match = format_match(raw)
    if args.json or args.raw:
        out = {"wav": meta, "result": match}
        if args.raw:
            out["raw"] = raw
        print(json.dumps(out, indent=2))
    else:
        print(
            f"WAV: {meta['path']} ({meta['sample_rate_hz']} Hz, {meta['duration_sec']:.2f} s)"
        )
        if match["matched"]:
            print(f"MATCH: {match['title']} — {match['artist']}")
            if match.get("url"):
                print(f"URL:   {match['url']}")
        else:
            print("NO MATCH")
    return 0 if match["matched"] else 1


if __name__ == "__main__":
    sys.exit(main())
