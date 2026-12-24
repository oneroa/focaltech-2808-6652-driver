#!/usr/bin/env bash
# Register focaltech6652 inside an unpacked libfprint source tree.
# Requires shokerplz/ft9362-driver/shared/focaltech_nn_* for the CNN matcher.
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
src=${1:?usage: apply-driver.sh <libfprint-source-dir> [ft9362-shared-dir]}
nn_dir=${2:-/tmp/ft9362-driver/shared}

if [[ ! -f "$nn_dir/focaltech_nn_weights.h" ]]; then
  echo "error: NN matcher files not found in $nn_dir" >&2
  echo "clone https://github.com/shokerplz/ft9362-driver or pass its shared/ dir." >&2
  exit 1
fi

cp "$nn_dir"/focaltech_nn_* "$src/libfprint/drivers/"
cp "$repo/driver/focaltech-6652.c" "$src/libfprint/drivers/focaltech6652.c"

sed -i \
  -e "s/^\(\s*\)'focaltech_moc',/\1'focaltech6652',\n&/" \
  -e "s/^\(\s*\)'focaltech_moc': {},/\1'focaltech6652': {},\n&/" \
  "$src/meson.build"

sed -i \
  -e "s|^\(\s*\)'focaltech_moc'\s*:|\1'focaltech6652' : [ 'drivers/focaltech6652.c', 'drivers/focaltech_nn_match.c', 'drivers/focaltech_nn_infer.c' ],\n&|" \
  "$src/libfprint/meson.build"

for f in meson.build libfprint/meson.build; do
  grep -q "'focaltech6652'" "$src/$f" || {
    echo "apply-driver.sh: failed to register driver in $f" >&2
    exit 1
  }
done
