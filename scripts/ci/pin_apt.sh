#!/usr/bin/env bash
# Install APT packages (exact pkg=version pins when supplied via --lockfile/SALUS_APT_LOCKFILE
# or pkg=ver arguments; otherwise records an honest unpinned snapshot of installed versions).
set -euo pipefail

LOCKFILE="${SALUS_APT_LOCKFILE:-}"
if [ "${1:-}" = "--lockfile" ]; then
  if [ $# -lt 2 ]; then
    echo "pin_apt.sh: --lockfile requires a path" >&2
    exit 2
  fi
  LOCKFILE="$2"
  shift 2
fi

PACKAGES=("$@")
if [ -n "$LOCKFILE" ]; then
  while IFS= read -r line; do
    line="${line%%#*}"
    line="$(echo "$line" | tr -d '[:space:]')"
    [ -n "$line" ] && PACKAGES+=("$line")
  done < "$LOCKFILE"
fi
if [ "${#PACKAGES[@]}" -eq 0 ]; then
  PACKAGES=(clang cmake ninja-build pkg-config libsqlite3-dev libicu-dev libssl-dev)
fi

ALL_PINNED=1
PKG_NAMES=()
for spec in "${PACKAGES[@]}"; do
  if [[ "$spec" != *=* ]]; then
    ALL_PINNED=0
  fi
  PKG_NAMES+=("${spec%%=*}")
done

sudo apt-get update
sudo apt-get install -y --no-install-recommends "${PACKAGES[@]}"

if [ "$ALL_PINNED" -eq 1 ]; then
  echo "=== Installed APT Package Versions (Version-Pinned) ==="
else
  echo "=== Installed APT Package Versions (Recorded Snapshot, Unpinned) ==="
fi
SNAPSHOT="$(dpkg-query -W -f='${Package}=${Version}\n' "${PKG_NAMES[@]}" | sort -u)"
printf '%s\n' "$SNAPSHOT"
if [ -n "${SALUS_APT_RECORD_OUT:-}" ]; then
  printf '%s\n' "$SNAPSHOT" > "${SALUS_APT_RECORD_OUT}"
fi
