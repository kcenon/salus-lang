#!/usr/bin/env bash
# Install and record exact versions of Homebrew formulas for reproducible macOS CI runs (K-7).
set -euo pipefail

FORMULAS=("$@")
if [ "${#FORMULAS[@]}" -eq 0 ]; then
  FORMULAS=(cmake ninja openssl@3 icu4c)
fi

HOMEBREW_NO_AUTO_UPDATE=1 brew install "${FORMULAS[@]}"

echo "=== Pinned Homebrew Formula Versions ==="
brew list --versions "${FORMULAS[@]}" | sort
