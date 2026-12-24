#!/usr/bin/env bash
# Register focaltech6652 (with OpenCV SIFT+RANSAC matcher) inside an unpacked libfprint tree.
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
src=${1:?usage: apply-driver.sh <libfprint-source-dir>}

cp "$repo/driver/focaltech-6652.c" "$src/libfprint/drivers/focaltech6652.c"
cp "$repo/driver/focaltech_6652_sift.cpp" "$src/libfprint/drivers/focaltech_6652_sift.cpp"
cp "$repo/driver/focaltech_6652_sift.h" "$src/libfprint/drivers/focaltech_6652_sift.h"

python3 - "$src" <<'EOF'
import sys

tree = sys.argv[1]

# 1. Patch top-level meson.build: add focaltech6652 + opencv helper
p = f"{tree}/meson.build"
s = open(p).read()
if "'focaltech6652'" not in s:
    if "'focaltech_moc': {}," in s:
        s = s.replace(
            "'focaltech_moc': {},",
            "'focaltech6652': { 'helper': ['opencv'] },\n    'focaltech_moc': {},",
            1,
        )
    elif "'focaltech_moc'," in s:
        s = s.replace(
            "'focaltech_moc',",
            "'focaltech6652',\n    'focaltech_moc',",
        )
    else:
        raise RuntimeError("Could not find focaltech_moc entry in meson.build")

if "'focaltech6652' : [ 'opencv' ]" not in s and "'elanspi' : [ 'udev' ]," in s:
    s = s.replace(
        "'elanspi' : [ 'udev' ],",
        "'elanspi' : [ 'udev' ],\n    'focaltech6652' : [ 'opencv' ],",
        1,
    )

if "dependency('opencv4'" not in s:
    assert "elif i == 'udev'" in s, "Could not find driver_helpers loop in meson.build"
    s = s.replace(
        "elif i == 'udev'",
        "elif i == 'opencv'\n"
        "        opencv_dep = dependency('opencv4', required: true)\n"
        "        optional_deps += opencv_dep\n"
        "    elif i == 'udev'",
        1,
    )

open(p, "w").write(s)

# 2. Patch libfprint/meson.build: add driver sources & opencv helper stub
p = f"{tree}/libfprint/meson.build"
s = open(p).read()
if "'focaltech6652'" not in s:
    s = s.replace(
        "'focaltech_moc' :",
        "'focaltech6652' : [ 'drivers/focaltech6652.c', 'drivers/focaltech_6652_sift.cpp' ],\n    'focaltech_moc' :",
        1,
    )
    if "'focaltech6652'" not in s:
        s = s.replace(
            "'focaltech_moc':",
            "'focaltech6652': [ 'drivers/focaltech6652.c', 'drivers/focaltech_6652_sift.cpp' ],\n    'focaltech_moc':",
            1,
        )

if "'opencv'" not in s:
    if "'udev': files()," in s:
        s = s.replace("'udev': files(),", "'udev': files(),\n    'opencv': files(),", 1)
    elif "'udev' :" in s:
        s = s.replace("'udev' :", "'opencv' :\n        [ ],\n    'udev' :", 1)
    else:
        raise RuntimeError("Could not add opencv entry to helper_sources in libfprint/meson.build")

assert "'focaltech6652'" in s, "Could not register focaltech6652 in libfprint/meson.build"
open(p, "w").write(s)
print("Registered focaltech6652 (SIFT+RANSAC / OpenCV4) in", tree)
EOF
