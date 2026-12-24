# focaltech-2808-6652-driver

Open-source userspace driver research and prototype for the **HOLTEK / FocalTech `2808:6652`** (FT9362 family, Match-on-Host) fingerprint sensor found in the **Samsung Galaxy Book3 (`750XFH`)** on Linux.

> **Status:** Stage 1 (USB proof-of-life & frame capture) and Stage 2 (80×64 geometry, FPN calibration & touch detection prototype) are working on real hardware. Next up is Stage 3 (`libfprint` driver adaptation and Arch/Omarchy packaging).

## Hardware & Protocol Summary

- **USB ID:** `2808:6652` (HOLTEK / FocalTech Fingerprint Device, Full Speed 12 Mbps)
- **Endpoints:** Bulk OUT `0x03`, Bulk IN `0x81`
- **Sensor:** FT9362 (`chip_id = 0x9362`, `rev = 0x4C`)
- **Frame geometry:** `80×64` pixels, 16-bit big-endian (`uint16`, 12-bit ADC, `10,240` bytes/frame, ~82 ms/frame)
- **Key wake-up command:** `44 80 00 00` after `4c 00 00 00` (required on cold boot; without it `0x9A8B` returns `0x0000` and frames are zeroed)

See [RESEARCH.md](./RESEARCH.md) for the full reverse-engineering notes, discarded approaches, and roadmap.

## Quick Start (Python prototype)

Requires `uv` and read/write USB access to `/dev/bus/usb/<bus>/<dev>` for `2808:6652`.

```bash
uv venv .venv
uv pip install --python .venv/bin/python pyusb numpy pillow
```

### 1. Capture baseline & fingerprint frames

```bash
# Baseline (no finger)
.venv/bin/python scripts/probe_usb.py --frames 2 --save-prefix /tmp/ft6652_base

# Fingerprint (with finger on sensor)
.venv/bin/python scripts/probe_usb.py --frames 1 --save-prefix /tmp/ft6652_finger --diff-against /tmp/ft6652_base_1.raw
```

### 2. Live FPN-calibrated touch detector

```bash
.venv/bin/python scripts/monitor_touch.py --calib-frames 4 --duration 15 --save-dir /tmp
```

## Privacy Note

Biometric captures (`*.raw`, `*.png`, `*.bmp`, `*.pgm`, `*.pcapng`, `*.bin`) are **strictly gitignored**. Always save test captures outside the repo (e.g., `/tmp`).

## References

- [libfprint issue #746](https://gitlab.freedesktop.org/libfprint/libfprint/-/work_items/746)
- [V8V88V8V88/libfprint (`ft9366` branch)](https://github.com/V8V88V8V88/libfprint/tree/ft9366) & [ft9366-rek](https://github.com/V8V88V8V88/ft9366-rek)
- [shokerplz/ft9362-driver](https://github.com/shokerplz/ft9362-driver)
- [inevitableDivu/focaltech-2808-6658-driver](https://github.com/inevitableDivu/focaltech-2808-6658-driver)
- [ArtuEG/fte3600-fingerprint-linux](https://github.com/ArtuEG/fte3600-fingerprint-linux)
