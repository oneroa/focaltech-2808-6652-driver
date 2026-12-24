#!/usr/bin/env python3
"""USB driver prototype & frame capture for HOLTEK / FocalTech 2808:6652 (FT9362)."""

import argparse
import sys
import time
import numpy as np
from PIL import Image
import usb.core
import usb.util

VID = 0x2808
PID = 0x6652
EP_OUT = 0x03
EP_IN = 0x81

FRAME_W = 64
FRAME_H = 80
FRAME_PIXELS = FRAME_W * FRAME_H


class FT9362Device:
    def __init__(self, verbose: bool = False):
        self.verbose = verbose
        self.dev = usb.core.find(idVendor=VID, idProduct=PID)
        if self.dev is None:
            raise RuntimeError(f"Device {VID:04x}:{PID:04x} not found.")

        if self.dev.is_kernel_driver_active(0):
            self.dev.detach_kernel_driver(0)
        try:
            self.dev.set_configuration()
        except usb.core.USBError:
            pass
        usb.util.claim_interface(self.dev, 0)

    def close(self):
        usb.util.release_interface(self.dev, 0)
        usb.util.dispose_resources(self.dev)

    def write(self, data: bytes | list[int], timeout: int = 1000):
        raw = bytes(data)
        if self.verbose:
            print(f"  TX [{len(raw):2d}]: {raw[:24].hex(' ')}")
        self.dev.write(EP_OUT, raw, timeout=timeout)

    def read(self, size: int = 64, timeout: int = 1000) -> bytes:
        resp = bytes(self.dev.read(EP_IN, size, timeout=timeout))
        if self.verbose:
            print(f"  RX [{len(resp):5d}]: {resp[:24].hex(' ')}")
        return resp

    def write_reg8(self, reg: int, val: int):
        self.write([0x09, 0xF6, reg & 0xFF, val & 0xFF])

    def read_reg8(self, reg: int) -> int:
        self.write([0x08, 0xF7, reg & 0xFF, 0x00, 0x00])
        return self.read(1)[0]

    def write_reg16(self, addr: int, val: int):
        self.write([
            0x05, 0xFA,
            (addr >> 8) & 0xFF, addr & 0xFF,
            0x00, 0x01,
            (val >> 8) & 0xFF, val & 0xFF,
        ])

    def read_reg16(self, addr: int) -> int:
        self.write([0x04, 0xFB, (addr >> 8) & 0xFF, addr & 0xFF, 0x00, 0x01])
        return int.from_bytes(self.read(2), "big")

    def cmd(self, opcode: int):
        self.write([opcode & 0xFF, (~opcode) & 0xFF, 0x00])

    def init_sensor(self) -> dict:
        """Wake USB bridge (44 80 00 00) and initialize FT9362."""
        self.write([0x4C, 0x00, 0x00, 0x00])
        gpio = self.read(4)
        self.write([0x44, 0x80, 0x00, 0x00])
        time.sleep(0.02)
        self.write([0x4C, 0x00, 0x00, 0x00])
        _ = self.read(4)

        chip_rev = self.read_reg8(0x9B)
        self.write_reg16(0x9A84, 0xFFFF)
        self.cmd(0x5A)
        status = self.read_reg8(0x80)
        if status != 0x50:
            self.cmd(0xC0)
        self.cmd(0xA5)
        chip_id = self.read_reg16(0x9A8B)

        return {
            "gpio": gpio.hex(" "),
            "chip_rev": chip_rev,
            "status": status,
            "chip_id": chip_id,
        }

    def capture_frame(self, dac: int = 0x40) -> np.ndarray:
        """Capture one 80x64 uint16 frame (12-bit ADC values)."""
        # Configure AFE for image scan (values from 2808:6652 Windows capture)
        self.write_reg16(0x9801, 0xFC80 | (dac & 0x7F))
        self.write_reg16(0x9800, 0x4FFE)
        self.write_reg16(0x9804, 0x27CA)
        self.write_reg16(0x9806, 0x04BB)
        self.write_reg16(0x980A, 0x0483)
        self.write_reg16(0x980B, 0x0208)
        self.write_reg16(0x9807, 0x12A1)
        self.write_reg16(0x9887, 0x0002)

        # Trigger scan
        self.cmd(0xC4)

        # Wait for scan complete (status 0x54)
        status = 0
        for _ in range(50):
            status = self.read_reg8(0x80)
            if status & 0x04:
                break
            time.sleep(0.005)
        if not (status & 0x04):
            raise TimeoutError(f"Scan did not complete (status=0x{status:02x})")

        # Enable SRAM readout and burst-read 0x1400 words = 10240 bytes
        self.write_reg16(0x9800, 0x4FFF)
        self.write([0x06, 0xF9, 0x9A, 0x05, 0x14, 0x00])
        raw = self.read(FRAME_PIXELS * 2, timeout=2000)

        # Clear frame IRQ & return to idle
        self.write_reg16(0x9A84, 0x0020)
        self.cmd(0x5A)
        _ = self.read_reg8(0x80)
        self.cmd(0xC0)
        self.cmd(0xA5)

        if len(raw) != FRAME_PIXELS * 2:
            raise RuntimeError(f"Unexpected frame length: {len(raw)} bytes")

        return np.frombuffer(raw, dtype=">u2").reshape((FRAME_H, FRAME_W)).copy()


def save_png(arr: np.ndarray, path: str):
    lo, hi = np.percentile(arr, [2, 98])
    if hi <= lo:
        hi = lo + 1.0
    norm = np.clip((arr.astype(np.float32) - lo) / (hi - lo) * 255.0, 0, 255).astype(np.uint8)
    Image.fromarray(norm, mode="L").save(path)


def main():
    parser = argparse.ArgumentParser(description="Probe & capture from FocalTech 2808:6652.")
    parser.add_argument("--frames", type=int, default=2, help="Number of frames to capture")
    parser.add_argument("--delay", type=float, default=0.1, help="Delay between frames (s)")
    parser.add_argument("--dac", type=lambda x: int(x, 0), default=0x40, help="AFE DAC offset (0..127, default 0x40)")
    parser.add_argument("--save-prefix", type=str, default=None, help="Optional prefix to save .raw and .png (e.g. /tmp/ft_base)")
    parser.add_argument("--diff-against", type=str, default=None, help="Optional baseline .raw file to subtract (FPN removal)")
    parser.add_argument("--verbose", action="store_true", help="Log all USB packets")
    args = parser.parse_args()

    baseline = None
    if args.diff_against:
        baseline = np.fromfile(args.diff_against, dtype=">u2").reshape((FRAME_H, FRAME_W))

    dev = FT9362Device(verbose=args.verbose)
    try:
        info = dev.init_sensor()
        print(
            f"Init OK: chip_id=0x{info['chip_id']:04X}, rev=0x{info['chip_rev']:02X}, "
            f"status=0x{info['status']:02X}, gpio={info['gpio']}"
        )

        frames = []
        for i in range(1, args.frames + 1):
            t0 = time.perf_counter()
            frame = dev.capture_frame(dac=args.dac)
            dt_ms = (time.perf_counter() - t0) * 1000.0
            print(
                f"Frame #{i} ({dt_ms:.1f} ms): shape={frame.shape} | "
                f"min={frame.min()} max={frame.max()} mean={frame.mean():.1f} std={frame.std():.1f}"
            )
            frames.append(frame)

            if args.save_prefix:
                raw_path = f"{args.save_prefix}_{i}.raw"
                png_path = f"{args.save_prefix}_{i}.png"
                frame.astype(">u2").tofile(raw_path)
                save_png(frame, png_path)
                print(f"  saved -> {raw_path} & {png_path}")

            if baseline is not None:
                delta = baseline.astype(np.int32) - frame.astype(np.int32)
                print(
                    f"  vs baseline: mean_delta={delta.mean():.1f} std={delta.std():.1f} "
                    f"p5={np.percentile(delta, 5):.0f} p95={np.percentile(delta, 95):.0f}"
                )
                if args.save_prefix:
                    diff_png = f"{args.save_prefix}_{i}_diff.png"
                    save_png(delta, diff_png)
                    print(f"  saved diff -> {diff_png}")

            if i < args.frames:
                time.sleep(args.delay)

        if len(frames) >= 2:
            diff = np.abs(frames[1].astype(np.int32) - frames[0].astype(np.int32))
            print(
                f"Frame delta (2 vs 1): mean_abs={diff.mean():.2f} "
                f"max_abs={diff.max()} nonzero={int((diff > 0).sum())}/{diff.size}"
            )
    finally:
        dev.close()


if __name__ == "__main__":
    main()
