#!/usr/bin/env python3
"""Internal USB-Serial capture tool for Bog (466x466 AMOLED stills, MP4 clips, and GIFs).

Examples:
  python3 tools/bog_capture.py still bog.png
  python3 tools/bog_capture.py still bog.bmp
  python3 tools/bog_capture.py video bog.mp4 -t 10
  python3 tools/bog_capture.py gif bog.gif -t 6
"""

import argparse
import glob
import os
import signal
import struct
import subprocess
import sys
import tempfile
import time

import serial

MAGIC = b"BOGF"
END_MARKER = b"BEND"


def find_port(explicit: str | None) -> str:
    if explicit:
        return explicit
    ports = sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/ttyACM*"))
    if not ports:
        sys.exit("No Bog USB serial port found (/dev/cu.usbmodem* or /dev/ttyACM*). Plug in Bog via USB-C.")
    return ports[0]


def open_serial(port: str) -> serial.Serial:
    ser = serial.Serial(port, 115200, timeout=0.5)
    # Drain any buffered log lines
    time.sleep(0.05)
    ser.reset_input_buffer()
    return ser


def read_exact(ser: serial.Serial, n: int, timeout_s: float = 5.0) -> bytes:
    buf = bytearray()
    deadline = time.time() + timeout_s
    while len(buf) < n:
        if time.time() > deadline:
            raise TimeoutError(f"Timed out reading {n} bytes (got {len(buf)})")
        chunk = ser.read(min(8192, n - len(buf)))
        if chunk:
            buf.extend(chunk)
    return bytes(buf)


def read_frame(ser: serial.Serial, timeout_s: float = 5.0) -> tuple[str, bytes]:
    """Scan past any log text until MAGIC, then read a complete framed BOGF...BEND packet."""
    window = bytearray()
    deadline = time.time() + timeout_s
    while True:
        if time.time() > deadline:
            raise TimeoutError("Timed out waiting for BOGF frame header")
        b = ser.read(1)
        if not b:
            continue
        window.extend(b)
        if len(window) > 4:
            del window[:-4]
        if bytes(window) == MAGIC:
            break

    meta = read_exact(ser, 8, timeout_s=timeout_s)
    fmt = chr(meta[0])
    length = struct.unpack_from("<I", meta, 4)[0]
    if length == 0 or length > 1024 * 1024:
        raise ValueError(f"Invalid frame length: {length}")
    payload = read_exact(ser, length, timeout_s=max(timeout_s, 10.0))
    tail = read_exact(ser, 4, timeout_s=2.0)
    if tail != END_MARKER:
        raise ValueError(f"Bad frame end marker: {tail!r}")
    return fmt, payload


def cmd_still(args: argparse.Namespace) -> None:
    port = find_port(args.port)
    ext = os.path.splitext(args.output)[1].lower()
    use_jpg = (ext in (".jpg", ".jpeg"))
    ser = open_serial(port)
    try:
        t0 = time.time()
        cmd = f"CAP_JPG {args.quality}\n" if use_jpg else "CAP_BMP\n"
        ser.write(cmd.encode("ascii"))
        fmt, data = read_frame(ser, timeout_s=8.0)
        dt = (time.time() - t0) * 1000.0
    finally:
        ser.close()

    if ext == ".png" and fmt == "B":
        with tempfile.NamedTemporaryFile(suffix=".bmp", delete=False) as tf:
            tf.write(data)
            tmp_bmp = tf.name
        try:
            subprocess.run(
                ["ffmpeg", "-y", "-loglevel", "error", "-i", tmp_bmp, args.output],
                check=True,
            )
        finally:
            os.unlink(tmp_bmp)
        print(f"Saved lossless 466x466 PNG -> {args.output} ({os.path.getsize(args.output):,} B, captured in {dt:.0f} ms)")
    else:
        with open(args.output, "wb") as f:
            f.write(data)
        kind = "JPEG" if fmt == "J" else "24-bit BMP"
        print(f"Saved 466x466 {kind} -> {args.output} ({len(data):,} B, captured in {dt:.0f} ms)")


def cmd_record(args: argparse.Namespace, as_gif: bool) -> None:
    port = find_port(args.port)
    ser = open_serial(port)
    stop_flag = False

    def on_sigint(_sig, _frame):
        nonlocal stop_flag
        stop_flag = True

    old_handler = signal.signal(signal.SIGINT, on_sigint)

    frames: list[tuple[float, bytes]] = []
    t_start = time.time()
    try:
        ser.write(f"CAP_STREAM {args.fps} {args.quality} {args.size}\n".encode("ascii"))
        print(f"Recording {args.size}x{args.size} from {port} for up to {args.seconds:.1f}s (target {args.fps} fps, Ctrl+C to stop early)...")
        while not stop_flag and (time.time() - t_start) < args.seconds:
            fmt, data = read_frame(ser, timeout_s=4.0)
            if fmt == "J":
                frames.append((time.time() - t_start, data))
    finally:
        # Stop Bog's USB stream cleanly
        try:
            ser.write(b"q\n")
            ser.flush()
            time.sleep(0.15)
            ser.reset_input_buffer()
        except Exception:
            pass
        ser.close()
        signal.signal(signal.SIGINT, old_handler)

    if len(frames) < 2:
        sys.exit("Captured fewer than 2 frames — nothing to encode.")

    duration = max(0.2, frames[-1][0] - frames[0][0])
    real_fps = (len(frames) - 1) / duration
    avg_kb = sum(len(d) for _, d in frames) / len(frames) / 1024.0
    print(f"Captured {len(frames)} frames in {duration:.2f}s ({real_fps:.1f} fps, avg {avg_kb:.1f} KB/frame). Encoding...")

    # Feed captured MJPEG frames into ffmpeg at the measured real frame rate
    if as_gif:
        ff_cmd = [
            "ffmpeg", "-y", "-loglevel", "error",
            "-f", "mjpeg", "-framerate", f"{real_fps:.3f}", "-i", "pipe:0",
            "-vf", "fps=12,scale=466:466:flags=lanczos,split[s0][s1];[s0]palettegen[p];[s1][p]paletteuse",
            args.output,
        ]
    else:
        ff_cmd = [
            "ffmpeg", "-y", "-loglevel", "error",
            "-f", "mjpeg", "-framerate", f"{real_fps:.3f}", "-i", "pipe:0",
            "-c:v", "libx264", "-crf", "18", "-pix_fmt", "yuv420p", "-movflags", "+faststart",
            args.output,
        ]

    proc = subprocess.Popen(ff_cmd, stdin=subprocess.PIPE)
    assert proc.stdin is not None
    for _, jpg in frames:
        proc.stdin.write(jpg)
    proc.stdin.close()
    rc = proc.wait()
    if rc != 0:
        sys.exit(f"ffmpeg failed with exit code {rc}")

    print(f"Saved -> {args.output} ({os.path.getsize(args.output):,} B)")


def main() -> None:
    p = argparse.ArgumentParser(description="Capture 466x466 stills, MP4 videos, and GIFs from Bog over USB.")
    p.add_argument("-p", "--port", help="USB serial port (auto-detects /dev/cu.usbmodem* by default)")
    sub = p.add_subparsers(dest="cmd", required=True)

    ps = sub.add_parser("still", help="Capture a single still (.png, .bmp, or .jpg)")
    ps.add_argument("output", help="Output filename (e.g. bog.png, bog.bmp, bog.jpg)")
    ps.add_argument("-q", "--quality", type=int, default=92, help="JPEG quality if saving .jpg (default 92)")

    pv = sub.add_parser("video", help="Record an H.264 MP4 clip over USB")
    pv.add_argument("output", help="Output .mp4 filename")
    pv.add_argument("-t", "--seconds", type=float, default=10.0, help="Max recording duration in seconds (default 10)")
    pv.add_argument("--fps", type=int, default=15, help="Target capture fps (default 15)")
    pv.add_argument("--size", type=int, choices=[240, 320, 466], default=320, help="Stream resolution (default 320; use 240 for ~13 fps or 466 for full-res)")
    pv.add_argument("-q", "--quality", type=int, default=80, help="JPEG stream quality 40-95 (default 80)")

    pg = sub.add_parser("gif", help="Record an optimized GIF over USB")
    pg.add_argument("output", help="Output .gif filename")
    pg.add_argument("-t", "--seconds", type=float, default=6.0, help="Max recording duration in seconds (default 6)")
    pg.add_argument("--fps", type=int, default=15, help="Target capture fps (default 15)")
    pg.add_argument("--size", type=int, choices=[240, 320, 466], default=320, help="Stream resolution (default 320; use 240 for ~13 fps or 466 for full-res)")
    pg.add_argument("-q", "--quality", type=int, default=80, help="JPEG stream quality 40-95 (default 80)")

    args = p.parse_args()
    if args.cmd == "still":
        cmd_still(args)
    elif args.cmd == "video":
        cmd_record(args, as_gif=False)
    elif args.cmd == "gif":
        cmd_record(args, as_gif=True)


if __name__ == "__main__":
    main()
