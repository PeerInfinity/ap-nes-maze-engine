#!/usr/bin/env bash
# Install the pinned llvm-mos SDK (toolchain.env) into <dest>; <dest>/llvm-mos/bin/mos-nes-mmc3-clang results.
# Usage: scripts/install-llvm-mos.sh <dest>     (locally: ~/CC/tools/llvm-mos)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
# shellcheck source=/dev/null
. "$here/toolchain.env"
dest=${1:?usage: install-llvm-mos.sh <dest>}
mkdir -p "$dest/dl"
tarball="$dest/dl/llvm-mos-linux-$LLVM_MOS_VERSION.tar.xz"
if [ ! -f "$tarball" ]; then
  curl -fsSL -o "$tarball.part" "https://github.com/llvm-mos/llvm-mos-sdk/releases/download/$LLVM_MOS_VERSION/llvm-mos-linux.tar.xz"
  mv "$tarball.part" "$tarball"
fi
echo "$LLVM_MOS_SHA256  $tarball" | sha256sum -c -
rm -rf "${dest:?}/llvm-mos"
tar -xJf "$tarball" -C "$dest"
"$dest/llvm-mos/bin/clang" --version | head -1
