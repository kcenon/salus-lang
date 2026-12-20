#!/usr/bin/env bash
# Install and record exact installed versions of Homebrew formulas (honest snapshot).
set -euo pipefail

FORMULAS=("$@")
if [ "${#FORMULAS[@]}" -eq 0 ]; then
  FORMULAS=(cmake ninja openssl@3 icu4c)
fi

HOMEBREW_NO_AUTO_UPDATE=1 brew install "${FORMULAS[@]}"

echo "=== Installed Homebrew Formula Versions (Recorded Snapshot, Unpinned) ==="
SNAPSHOT="$(brew list --versions "${FORMULAS[@]}" | sort -u)"
printf '%s\n' "$SNAPSHOT"
if [ -n "${SALUS_BREW_RECORD_OUT:-}" ]; then
  printf '%s\n' "$SNAPSHOT" > "${SALUS_BREW_RECORD_OUT}"
fi
