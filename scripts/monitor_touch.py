#!/usr/bin/env python3
"""Calibrate FPN baseline and monitor finger-down / finger-up events on 2808:6652."""

from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from ft6652.device import DEFAULT_DAC, FT6652Device, measure_touch, normalize_u8, subtract_fpn


def main():
    parser = argparse.ArgumentParser(description="Live FPN-calibrated touch detector for FocalTech 2808:6652.")
    parser.add_argument("--calib-frames", type=int, default=4, help="Empty frames to average for FPN baseline")
    parser.add_argument("--dac", type=lambda x: int(x, 0), default=DEFAULT_DAC, help="AFE DAC offset (default 0x40)")
    parser.add_argument("--interval", type=float, default=0.1, help="Polling interval in seconds")
    parser.add_argument("--duration", type=float, default=15.0, help="Monitor duration in seconds (0 = infinite)")
    parser.add_argument("--min-mean", type=float, default=35.0, help="Minimum mean delta for finger-down")
    parser.add_argument("--min-p95", type=float, default=80.0, help="Minimum p95 delta for finger-down")
    parser.add_argument("--save-dir", type=str, default=None, help="Optional dir to save touched diff PNGs (e.g. /tmp)")
    args = parser.parse_args()

    save_dir = Path(args.save_dir) if args.save_dir else None
    if save_dir:
        save_dir.mkdir(parents=True, exist_ok=True)

    with FT6652Device() as dev:
        info = dev.init_sensor()
        print(f"Init OK: chip_id=0x{info['chip_id']:04X}, rev=0x{info['chip_rev']:02X}")

        print(f"Calibrating FPN baseline ({args.calib_frames} empty frames, keep finger off)...")
        baseline, noise_std = dev.calibrate_fpn(n_frames=args.calib_frames, dac=args.dac)
        print(f"Baseline ready: mean={baseline.mean():.1f}, std={baseline.std():.1f}, noise_std={noise_std:.2f}")

        t_start = time.monotonic()
        was_touched = False
        capture_idx = 0

        try:
            while args.duration <= 0 or (time.monotonic() - t_start) < args.duration:
                frame = dev.capture_frame(dac=args.dac)
                touched, mean_d, std_d, p95_d = measure_touch(
                    frame,
                    baseline,
                    min_mean_delta=args.min_mean,
                    min_p95_delta=args.min_p95,
                )

                if touched and not was_touched:
                    capture_idx += 1
                    print(f"[DOWN #{capture_idx}] mean={mean_d:+.1f} std={std_d:.1f} p95={p95_d:+.1f}")
                    if save_dir:
                        diff_u8 = normalize_u8(subtract_fpn(frame, baseline))
                        out_path = save_dir / f"ft6652_touch_{capture_idx}.png"
                        Image.fromarray(diff_u8, mode="L").save(out_path)
                        print(f"  saved -> {out_path}")
                elif not touched and was_touched:
                    print(f"[UP]       mean={mean_d:+.1f} std={std_d:.1f} p95={p95_d:+.1f}")

                was_touched = touched
                time.sleep(args.interval)
        except KeyboardInterrupt:
            print("\nStopped.")

        print(f"Done. Touches detected: {capture_idx}")


if __name__ == "__main__":
    main()
