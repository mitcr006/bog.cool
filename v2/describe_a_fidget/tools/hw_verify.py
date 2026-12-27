#!/usr/bin/env python3
"""
Hardware verification harness for Bog V2 "Describe-a-Fidget" device interpreter.

Runs against a live Bog board over USB-Serial (/dev/cu.usbmodem*):
  1. Defence-in-depth hostile/malformed design rejection tests (on-device design_io_import_json)
  2. V1 regression check (built-in fidgets + V1 custom design import & execution)
  3. All 3 V2 demos (Campfire, Marbles, Bubble) imported, executed, benchmarked (FPS + heap + NVS),
     and captured directly from Bog's 466x466 AMOLED framebuffer.
"""

from __future__ import annotations

import argparse
import copy
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import serial

ROOT = Path(__file__).resolve().parent.parent
DEMOS = ROOT / "demos"
MAGIC = b"BOGF"
END_MARKER = b"BEND"


def drain_and_read(ser: serial.Serial, wait_s: float = 0.25) -> str:
    time.sleep(wait_s)
    out = bytearray()
    while ser.in_waiting:
        out.extend(ser.read(ser.in_waiting))
        time.sleep(0.02)
    return out.decode("utf-8", "replace")


def send_cmd(ser: serial.Serial, cmd: str, expect_prefix: str, timeout_s: float = 4.0) -> Tuple[str, str]:
    ser.reset_input_buffer()
    ser.write((cmd + "\n").encode("ascii"))
    ser.flush()
    buf = ""
    full = ""
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        chunk = ser.read(ser.in_waiting or 1)
        if chunk:
            text = chunk.decode("utf-8", "replace")
            buf += text
            full += text
            while "\n" in buf:
                line, buf = buf.split("\n", 1)
                s = line.strip()
                if s.startswith(expect_prefix):
                    return s, full
    raise TimeoutError(f"Timed out waiting for '{expect_prefix}' after '{cmd}'. Got:\n{full[-400:]}")


def import_json_bytes(ser: serial.Serial, payload: bytes, timeout_s: float = 10.0) -> str:
    ser.reset_input_buffer()
    header = f"IMPORT_JSON {len(payload)}\n".encode("ascii")
    ser.write(header)
    ser.flush()

    # Wait for complete READY or IMPORT_ERR line
    buf = ""
    full = ""
    deadline = time.time() + 4.0
    ready = False
    while time.time() < deadline:
        chunk = ser.read(ser.in_waiting or 1)
        if chunk:
            text = chunk.decode("utf-8", "replace")
            buf += text
            full += text
            while "\n" in buf:
                line, buf = buf.split("\n", 1)
                s = line.strip()
                if s.startswith("IMPORT_ERR"):
                    return s
                if s.startswith("READY "):
                    ready = True
                    break
            if ready:
                break
    if not ready:
        raise TimeoutError(f"Did not receive READY for IMPORT_JSON {len(payload)}. Got:\n{full[-300:]}")

    # Stream raw JSON bytes in small chunks with brief pacing for USB-Serial-JTAG RX FIFO
    chunk_sz = 128
    for off in range(0, len(payload), chunk_sz):
        ser.write(payload[off : off + chunk_sz])
        ser.flush()
        time.sleep(0.004)

    # Wait for complete IMPORT_OK or IMPORT_ERR line
    buf = ""
    full = ""
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        chunk = ser.read(ser.in_waiting or 1)
        if chunk:
            text = chunk.decode("utf-8", "replace")
            buf += text
            full += text
            while "\n" in buf:
                line, buf = buf.split("\n", 1)
                s = line.strip()
                if s.startswith("IMPORT_OK") or s.startswith("IMPORT_ERR"):
                    return s
    raise TimeoutError(f"Timed out waiting for IMPORT_OK/IMPORT_ERR. Got:\n{full[-400:]}")


def read_exact(ser: serial.Serial, n: int, timeout_s: float = 8.0) -> bytes:
    buf = bytearray()
    deadline = time.time() + timeout_s
    while len(buf) < n:
        if time.time() > deadline:
            raise TimeoutError(f"Timed out reading {n} bytes (got {len(buf)})")
        chunk = ser.read(min(8192, n - len(buf)))
        if chunk:
            buf.extend(chunk)
    return bytes(buf)


def capture_png(ser: serial.Serial, out_png: Path) -> None:
    ser.reset_input_buffer()
    ser.write(b"CAP_BMP\n")
    ser.flush()
    window = bytearray()
    deadline = time.time() + 6.0
    while True:
        if time.time() > deadline:
            raise TimeoutError("Timed out waiting for BOGF header")
        b = ser.read(1)
        if not b:
            continue
        window.extend(b)
        if len(window) > 4:
            del window[:-4]
        if bytes(window) == MAGIC:
            break
    meta = read_exact(ser, 8, timeout_s=5.0)
    length = struct.unpack_from("<I", meta, 4)[0]
    bmp = read_exact(ser, length, timeout_s=12.0)
    tail = read_exact(ser, 4, timeout_s=2.0)
    if tail != END_MARKER:
        raise ValueError(f"Bad BEND marker: {tail!r}")

    out_png.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(suffix=".bmp", delete=False) as tf:
        tf.write(bmp)
        tmp_bmp = tf.name
    try:
        subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-i", tmp_bmp, str(out_png)], check=True)
    finally:
        os.unlink(tmp_bmp)


def parse_stat(line: str) -> Dict[str, str]:
    res: Dict[str, str] = {}
    for tok in line.split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            res[k] = v
    return res


def wait_for_device(ser: serial.Serial, timeout_s: float = 20.0) -> Dict[str, str]:
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        try:
            line, _ = send_cmd(ser, "V2_STAT", "V2_STAT ", timeout_s=2.0)
            return parse_stat(line)
        except TimeoutError:
            time.sleep(0.5)
    raise TimeoutError("Device did not respond to V2_STAT after boot")


def launch_and_measure(ser: serial.Serial, fid: int, settle_s: float = 4.6,
                       capture_to: Optional[Path] = None) -> Dict[str, str]:
    send_cmd(ser, f"LAUNCH {fid}", "LAUNCH_OK ", timeout_s=3.0)
    time.sleep(settle_s)
    line, _ = send_cmd(ser, "V2_STAT", "V2_STAT ", timeout_s=3.0)
    st = parse_stat(line)
    if capture_to is not None:
        capture_png(ser, capture_to)
    return st


def run_hostile_tests(ser: serial.Serial) -> List[Tuple[str, bool, str]]:
    campfire = json.loads((DEMOS / "demo_a_campfire.json").read_text("utf-8"))
    marbles = json.loads((DEMOS / "demo_b_marbles.json").read_text("utf-8"))
    bubble = json.loads((DEMOS / "demo_c_bubble.json").read_text("utf-8"))

    cases: List[Tuple[str, bytes]] = []
    # 1. Oversized (> 256 KB)
    cases.append(("oversized_256kb", b" " * (256 * 1024 + 8)))

    # 2. Excessive depth (> 12)
    deep = copy.deepcopy(campfire)
    cur: dict = deep
    for _ in range(15):
        cur["n"] = {}
        cur = cur["n"]
    cases.append(("depth_exceeded", json.dumps(deep).encode()))

    # 3. Wi-Fi / identity data
    bad_wifi = copy.deepcopy(marbles)
    bad_wifi["wifi_ssid"] = "MyHomeNet"
    cases.append(("wifi_identity_key", json.dumps(bad_wifi).encode()))

    # 4. Script / URL
    bad_url = copy.deepcopy(marbles)
    bad_url["fidgets_v2"][0]["prompt"] = "fetch https://evil.example/a.png"
    cases.append(("url_external_asset", json.dumps(bad_url).encode()))

    # 5. Game mechanic
    bad_game = copy.deepcopy(bubble)
    bad_game["fidgets_v2"][0]["score"] = 999
    cases.append(("game_mechanic_score", json.dumps(bad_game).encode()))

    # 6. Particle budget > 64
    bad_p = copy.deepcopy(campfire)
    bad_p["fidgets_v2"][0]["particles"]["budget"] = 120
    cases.append(("particle_budget_120", json.dumps(bad_p).encode()))

    # 7. Actor count > 16
    bad_a = copy.deepcopy(marbles)
    a0 = bad_a["fidgets_v2"][0]["actors"][0]
    bad_a["fidgets_v2"][0]["actors"] = [{**copy.deepcopy(a0), "id": f"m_{i}"} for i in range(17)]
    cases.append(("actor_budget_17", json.dumps(bad_a).encode()))

    # 8. Reserved system face glyph
    bad_g = copy.deepcopy(campfire)
    bad_g["fidgets_v2"][0]["idle"]["face_glyph"] = "low_battery"
    cases.append(("reserved_face_glyph", json.dumps(bad_g).encode()))

    # 9. Unknown meter reference
    bad_ref = copy.deepcopy(bubble)
    bad_ref["fidgets_v2"][0]["events"][1]["meter_id"] = "bogus_meter"
    cases.append(("unknown_meter_ref", json.dumps(bad_ref).encode()))

    # 10. Continuous gesture cooldown < 40 ms
    bad_cd = copy.deepcopy(bubble)
    bad_cd["fidgets_v2"][0]["gestures"][0]["cooldown_ms"] = 10
    cases.append(("continuous_cooldown_10ms", json.dumps(bad_cd).encode()))

    # 11. Malformed truncated JSON
    cases.append(("truncated_json", b'{"bog_design_version":2,"fidgets_v2":[{"slot":0'))

    results = []
    for name, payload in cases:
        resp = import_json_bytes(ser, payload)
        rejected = resp.startswith("IMPORT_ERR")
        results.append((name, rejected, resp))
    return results


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("-p", "--port", default="/dev/cu.usbmodem101")
    ap.add_argument("--capture-dir", type=Path, default=None)
    args = ap.parse_args()

    ser = serial.Serial(args.port, 115200, timeout=0.4)
    try:
        print("=== Waiting for Bog ===")
        boot_stat = wait_for_device(ser)
        print("Boot V2_STAT:", boot_stat)

        print("\n=== 1. Defence-in-Depth Hostile/Malformed Import Tests ===")
        hostile = run_hostile_tests(ser)
        all_rejected = True
        for name, ok, resp in hostile:
            print(f"  [{'PASS' if ok else 'FAIL'}] {name:26s} -> {resp}")
            if not ok:
                all_rejected = False
        if not all_rejected:
            return 1

        print("\n=== 2. V1 Regression Check (Built-in Fidgets + V1 Custom Design) ===")
        v1_rows = []
        for label, fid in [("Face (Home)", -1), ("V1 Ball (id=0)", 0), ("V1 Spinner (id=1)", 1), ("V1 Pool (id=41)", 41)]:
            st = launch_and_measure(ser, fid, settle_s=4.5)
            v1_rows.append((label, st))
            print(f"  {label:22s}: fps={st['fps']} render={st['render_ms']}ms dram={st['dram']}B psram={st['psram']}B")

        v1_bytes = (DEMOS / "v1_compat_sample.json").read_bytes()
        resp = import_json_bytes(ser, v1_bytes)
        print("  V1 design import:", resp)
        if not resp.startswith("IMPORT_OK"):
            return 1
        cap_v1 = (args.capture_dir / "v1_orbital_zen.png") if args.capture_dir else None
        st_v1c = launch_and_measure(ser, 32, settle_s=4.5, capture_to=cap_v1)
        print(f"  {'V1 Custom (id=32)':22s}: fps={st_v1c['fps']} render={st_v1c['render_ms']}ms dram={st_v1c['dram']}B psram={st_v1c['psram']}B")

        # Restore all built-in fidgets after the 6-fidget V1 sample import
        send_cmd(ser, "RESET_LAYOUT", "RESET_LAYOUT_OK", timeout_s=3.0)
        print("  Restored full built-in fidget layout (RESET_LAYOUT_OK)")

        print("\n=== 3. V2 Demo Imports & Live Hardware Benchmarks ===")
        demo_specs = [
            ("Demo A: Tiny Campfire", DEMOS / "demo_a_campfire.json", 32, "demo_a_campfire.png"),
            ("Demo B: Clack Marbles", DEMOS / "demo_b_marbles.json",  33, "demo_b_marbles.png"),
            ("Demo C: Hold Bubble",   DEMOS / "demo_c_bubble.json",   34, "demo_c_bubble.png"),
        ]
        for label, path, _fid, _png in demo_specs:
            r = import_json_bytes(ser, path.read_bytes())
            print(f"  Import {label:22s}: {r}")
            if not r.startswith("IMPORT_OK"):
                return 1

        for label, _path, fid, png_name in demo_specs:
            cap = (args.capture_dir / png_name) if args.capture_dir else None
            st = launch_and_measure(ser, fid, settle_s=4.6, capture_to=cap)
            print(
                f"  {label:22s} (id={fid}): fps={st['fps']} render={st['render_ms']}ms "
                f"dram={st['dram']}B (min={st['min_dram']}B) psram={st['psram']}B "
                f"v2_slots={st['v2_slots']} nvs={st['nvs_used']}/{int(st['nvs_used'])+int(st['nvs_free'])}"
            )

        # Verify Campfire sleepy transition after fire dies down (~11s)
        if args.capture_dir:
            print("\n=== 4. Campfire Sleepy-Face Decay Capture (~12s) ===")
            send_cmd(ser, "LAUNCH 32", "LAUNCH_OK ", timeout_s=3.0)
            time.sleep(12.5)
            st_slp = parse_stat(send_cmd(ser, "V2_STAT", "V2_STAT ", timeout_s=3.0)[0])
            capture_png(ser, args.capture_dir / "demo_a_campfire_sleepy.png")
            print(f"  Campfire sleepy state : fps={st_slp['fps']} render={st_slp['render_ms']}ms dram={st_slp['dram']}B psram={st_slp['psram']}B")

        print("\nALL HARDWARE CHECKS PASSED!")
        return 0
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
