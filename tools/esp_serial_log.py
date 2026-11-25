#!/usr/bin/env python3
"""Capture ESP32 UART logs to console + file; auto-reconnect if port drops."""
import sys
import time
from datetime import datetime

try:
    import serial
except ImportError:
    import subprocess

    subprocess.check_call([sys.executable, "-m", "pip", "install", "pyserial", "-q"])
    import serial


def stamp() -> str:
    return datetime.now().strftime("%H:%M:%S.%f")[:-3]


def main() -> int:
    port = sys.argv[1] if len(sys.argv) > 1 else "COM5"
    baud = int(sys.argv[2]) if len(sys.argv) > 2 else 115200
    log_path = (
        sys.argv[3]
        if len(sys.argv) > 3
        else r"C:\Users\10909\Desktop\BikeNavigation\navigation\logs\esp-serial.log"
    )

    print(f"[{stamp()}] open {port} @ {baud} -> {log_path}", flush=True)
    with open(log_path, "a", encoding="utf-8", errors="replace") as f:
        f.write(f"\n===== monitor start {datetime.now().isoformat()} {port}@{baud} =====\n")
        f.flush()
        while True:
            ser = None
            try:
                ser = serial.Serial(port, baud, timeout=0.2)
                print(f"[{stamp()}] connected", flush=True)
                f.write(f"[{stamp()}] connected\n")
                f.flush()
                buf = b""
                while True:
                    chunk = ser.read(4096)
                    if not chunk:
                        continue
                    buf += chunk
                    while b"\n" in buf:
                        line, buf = buf.split(b"\n", 1)
                        text = line.decode("utf-8", errors="replace").rstrip("\r")
                        out = f"[{stamp()}] {text}"
                        print(out, flush=True)
                        f.write(out + "\n")
                        f.flush()
            except Exception as e:
                msg = f"[{stamp()}] serial error: {e}; retry in 2s"
                print(msg, flush=True)
                try:
                    f.write(msg + "\n")
                    f.flush()
                except Exception:
                    pass
                try:
                    if ser is not None:
                        ser.close()
                except Exception:
                    pass
                time.sleep(2)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        print("stopped", flush=True)
        raise SystemExit(0)
