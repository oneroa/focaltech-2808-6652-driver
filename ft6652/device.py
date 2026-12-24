"""USB protocol, FPN calibration, and touch detection for FocalTech 2808:6652 (FT9362)."""

from __future__ import annotations

import time
import numpy as np
import usb.core
import usb.util

VID = 0x2808
PID = 0x6652
EP_OUT = 0x03
EP_IN = 0x81

FRAME_H = 80
FRAME_W = 64
FRAME_PIXELS = FRAME_H * FRAME_W

DEFAULT_DAC = 0x40


class FT6652Device:
    """Direct libusb/PyUSB interface for the FocalTech 2808:6652 sensor."""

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

    def __enter__(self) -> FT6652Device:
        return self

    def __exit__(self, *exc):
        self.close()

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
        """Wake the USB bridge (44 80 00 00) and verify FT9362 chip ID (0x9362)."""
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

        if chip_id != 0x9362:
            raise RuntimeError(f"Unexpected chip ID: 0x{chip_id:04X} (expected 0x9362)")

        return {
            "gpio": gpio.hex(" "),
            "chip_rev": chip_rev,
            "status": status,
            "chip_id": chip_id,
        }

    def capture_frame(self, dac: int = DEFAULT_DAC) -> np.ndarray:
        """Capture one 80x64 uint16 frame (12-bit ADC, big-endian)."""
        self.write_reg16(0x9801, 0xFC80 | (dac & 0x7F))
        self.write_reg16(0x9800, 0x4FFE)
        self.write_reg16(0x9804, 0x27CA)
        self.write_reg16(0x9806, 0x04BB)
        self.write_reg16(0x980A, 0x0483)
        self.write_reg16(0x980B, 0x0208)
        self.write_reg16(0x9807, 0x12A1)
        self.write_reg16(0x9887, 0x0002)

        self.cmd(0xC4)

        status = 0
        for _ in range(50):
            status = self.read_reg8(0x80)
            if status & 0x04:
                break
            time.sleep(0.005)
        if not (status & 0x04):
            raise TimeoutError(f"Scan did not complete (status=0x{status:02x})")

        self.write_reg16(0x9800, 0x4FFF)
        self.write([0x06, 0xF9, 0x9A, 0x05, 0x14, 0x00])
        raw = self.read(FRAME_PIXELS * 2, timeout=2000)

        self.write_reg16(0x9A84, 0x0020)
        self.cmd(0x5A)
        _ = self.read_reg8(0x80)
        self.cmd(0xC0)
        self.cmd(0xA5)

        if len(raw) != FRAME_PIXELS * 2:
            raise RuntimeError(f"Unexpected frame length: {len(raw)} bytes")

        return np.frombuffer(raw, dtype=">u2").reshape((FRAME_H, FRAME_W)).copy()

    def calibrate_fpn(self, n_frames: int = 5, dac: int = DEFAULT_DAC) -> tuple[np.ndarray, float]:
        """Compute an outlier-resistant median FPN baseline across n_frames empty captures."""
        if n_frames < 1:
            raise ValueError("n_frames must be >= 1")
        stack = np.stack([self.capture_frame(dac=dac).astype(np.float32) for _ in range(n_frames)], axis=0)
        baseline = np.median(stack, axis=0).astype(np.float32)
        noise_std = float(np.median(np.abs(stack - baseline)) * 1.4826)
        return baseline, noise_std


def subtract_fpn(frame: np.ndarray, baseline: np.ndarray) -> np.ndarray:
    """Return positive ridge signal (baseline - frame) as float32."""
    return baseline.astype(np.float32) - frame.astype(np.float32)


def measure_touch(
    frame: np.ndarray,
    baseline: np.ndarray,
    min_mean_delta: float = 35.0,
    min_p95_delta: float = 80.0,
) -> tuple[bool, float, float, float]:
    """Return (touched, mean_delta, std_delta, p95_delta) against the FPN baseline."""
    delta = subtract_fpn(frame, baseline)
    mean_d = float(delta.mean())
    std_d = float(delta.std())
    p95_d = float(np.percentile(delta, 95))
    touched = mean_d >= min_mean_delta and p95_d >= min_p95_delta
    return touched, mean_d, std_d, p95_d


def normalize_u8(arr: np.ndarray, low_pct: float = 2.0, high_pct: float = 98.0) -> np.ndarray:
    """Contrast-stretch a float/int 80x64 array into uint8 [0..255]."""
    lo, hi = np.percentile(arr, [low_pct, high_pct])
    if hi <= lo:
        hi = lo + 1.0
    return np.clip((arr.astype(np.float32) - lo) / (hi - lo) * 255.0, 0, 255).astype(np.uint8)
