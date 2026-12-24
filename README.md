# focaltech-2808-6652-driver

![Omarchy](https://img.shields.io/badge/Omarchy-Arch%20Linux-1e1e2e?style=flat-square&logo=archlinux&logoColor=1793d1)
![libfprint](https://img.shields.io/badge/libfprint-1.94.10-blue?style=flat-square)
![License](https://img.shields.io/badge/license-LGPL--2.1--or--later-green?style=flat-square)

Open-source userspace Linux driver for the **HOLTEK / FocalTech `2808:6652`** (FT9362 family, Match-on-Host) fingerprint sensor found in the **Samsung Galaxy Book3 (`750XFH`)**, built and tested on **Omarchy** (Arch Linux) with **OpenCV SIFT + RANSAC** matching and full `fprintd` / PAM integration.

> **Status:** Working end-to-end on real hardware (`2808:6652`) — `fprintd-enroll` (20/20 stages, 140–506 keypoints), `fprintd-verify`, and `omarchy-setup-security-fingerprint --terminal`.

## Hardware & Protocol Summary

- **USB ID:** `2808:6652` (HOLTEK / FocalTech Fingerprint Device, Full Speed 12 Mbps)
- **Endpoints:** Bulk OUT `0x03`, Bulk IN `0x81`
- **Sensor:** FT9362 (`chip_id = 0x9362`, `rev = 0x4C`)
- **Frame geometry:** `80×64` pixels (`64` wide × `80` tall), 16-bit big-endian (`uint16`, 12-bit ADC, `10,240` bytes/frame, ~82 ms/frame)
- **Cold-boot wake command:** `44 80 00 00` after `4c 00 00 00` (without it `0x9A8B` returns `0x0000` and frames are zeroed)
- **USB autosuspend fix:** `packaging/70-focaltech-6652.rules` sets `ATTR{power/control}="on"` to prevent bridge disconnect/re-enumeration (`libusb errno=5`)
- **Matcher:** **SIFT + RANSAC** (OpenCV) adapted from [`ArtuEG/fte3600-fingerprint-linux`](https://github.com/ArtuEG/fte3600-fingerprint-linux) (`LGPL-2.1-or-later`), using the full `64×80` frame

See [RESEARCH.md](./RESEARCH.md) for the full reverse-engineering notes, discarded approaches (including why `libfprint-ft9201` and the `shokerplz` CNN matcher did not work on `2808:6652`), and validation logs.

## Install on Arch Linux / Omarchy

> **Note:** Arch ships OpenCV 5 whose full `.pc` file pulls in `libopencv_viz` (VTK). `packaging/apply-driver.sh` automatically links only the minimal OpenCV 5 modules needed (`opencv_core`, `opencv_imgproc`, `opencv_features`, `opencv_calib`, `opencv_geometry`, `opencv_imgcodecs`, `opencv_flann`).

```bash
cd packaging
makepkg -Csf
sudo pacman -U libfprint-ft6652-git-1.94.10-8-x86_64.pkg.tar.zst
sudo systemctl restart fprintd
```

Then enroll and configure PAM (`sudo`, polkit, lock screen) via Omarchy:

```bash
omarchy-setup-security-fingerprint --terminal
```

### Rollback to stock Omarchy `libfprint-git`

```bash
yay -S libfprint-git && sudo systemctl restart fprintd
```

## Python Prototype & Diagnostics

```bash
uv venv .venv
uv pip install --python .venv/bin/python pyusb numpy pillow

# Capture baseline (no finger)
.venv/bin/python scripts/probe_usb.py --frames 2 --save-prefix /tmp/ft6652_base

# Capture fingerprint and subtract baseline
.venv/bin/python scripts/probe_usb.py --frames 1 --save-prefix /tmp/ft6652_finger --diff-against /tmp/ft6652_base_1.raw

# Live FPN-calibrated touch detector
.venv/bin/python scripts/monitor_touch.py --calib-frames 5 --duration 15 --save-dir /tmp
```

## Privacy Note

Biometric captures (`*.raw`, `*.png`, `*.bmp`, `*.pgm`, `*.pcapng`, `*.bin`) are **strictly gitignored**. Always save test captures outside the repo (e.g., `/tmp`).

## References

- [ArtuEG/fte3600-fingerprint-linux](https://github.com/ArtuEG/fte3600-fingerprint-linux) — LGPL-2.1-or-later SIFT + RANSAC matcher for FT9362 `64×80`
- [V8V88V8V88/libfprint (`ft9366` branch)](https://github.com/V8V88V8V88/libfprint/tree/ft9366) & [ft9366-rek](https://github.com/V8V88V8V88/ft9366-rek) — `44 80 00 00` bridge wake command & protocol docs
- [libfprint issue #746](https://gitlab.freedesktop.org/libfprint/libfprint/-/work_items/746) — `2808:6652` Windows capture & initial PoC
- [shokerplz/ft9362-driver](https://github.com/shokerplz/ft9362-driver) — packaging reference
- [inevitableDivu/focaltech-2808-6658-driver](https://github.com/inevitableDivu/focaltech-2808-6658-driver) — FPN & protocol notes
