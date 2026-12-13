#!/usr/bin/env bash
# Install and record exact versions of APT packages for reproducible CI runs (K-7).
set -euo pipefail

PACKAGES=("$@")
if [ "${#PACKAGES[@]}" -eq 0 ]; then
  PACKAGES=(clang cmake ninja-build pkg-config libsqlite3-dev libicu-dev libssl-dev)
fi

sudo apt-get update
sudo apt-get install -y --no-install-recommends "${PACKAGES[@]}"

echo "=== Pinned APT Package Versions ==="
dpkg-query -W -f='${Package}=${Version}\n' "${PACKAGES[@]}" | sort
