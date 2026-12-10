#!/usr/bin/env bash
# Build modules, userspace helpers, self-extracting installers and module zips.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

echo "== kernel modules =="
./scripts/build.sh

echo "== userspace helpers =="
./scripts/build-loader.sh

echo "== fallback symbol map =="
python3 scripts/mkmap.py

echo "== self-extracting installers =="
python3 scripts/package.py

echo "== APatch/KernelSU/Magisk module zips =="
python3 scripts/mkmodulezip.py

echo "== checksums =="
( cd dist && rm -f SHA256SUMS.txt && \
  for f in *; do [ "$f" = SHA256SUMS.txt ] || sha256sum "$f"; done > SHA256SUMS.txt )
cat dist/SHA256SUMS.txt

echo "== download/ folder (in-repo GitHub download) =="
python3 scripts/mkdownload.py

echo "== verify dist =="
python3 scripts/verify_dist.py
