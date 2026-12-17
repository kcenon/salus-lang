#!/usr/bin/env bash
# Install pinned static PIC OpenSSL 3.5.5 LTS libraries for kcenon::network on Linux CI.
set -euo pipefail

OPENSSL_VERSION="3.5.5"
OPENSSL_URL="https://github.com/openssl/openssl/releases/download/openssl-3.5.5/openssl-3.5.5.tar.gz"
OPENSSL_SHA256="b28c91532a8b65a1f983b4c28b7488174e4a01008e29ce8e69bd789f28bc2a89"
PREFIX="${1:-${OPENSSL_ROOT_DIR:-$HOME/.local/openssl-3.5.5}}"

if [ -f "$PREFIX/include/openssl/opensslv.h" ] \
   && [ -f "$PREFIX/lib/libssl.a" ] \
   && [ -f "$PREFIX/lib/libcrypto.a" ] \
   && grep -q "\"${OPENSSL_VERSION}\"" "$PREFIX/include/openssl/opensslv.h"; then
  echo "Using cached OpenSSL ${OPENSSL_VERSION} at ${PREFIX}"
  exit 0
fi

workdir="$(mktemp -d)"
cleanup() {
  rm -rf "$workdir"
}
trap cleanup EXIT

tarball="$workdir/openssl-${OPENSSL_VERSION}.tar.gz"
echo "Downloading OpenSSL ${OPENSSL_VERSION} from ${OPENSSL_URL}..."
curl -fsSL --retry 3 --retry-delay 5 "$OPENSSL_URL" -o "$tarball"
echo "${OPENSSL_SHA256}  ${tarball}" | sha256sum --strict --check -

tar -xzf "$tarball" -C "$workdir"
src_dir="$workdir/openssl-${OPENSSL_VERSION}"

mkdir -p "$PREFIX"
(
  cd "$src_dir"
  ./Configure --prefix="$PREFIX" --libdir=lib no-shared no-tests no-docs -fPIC
  make -j"$(nproc)" build_libs
  make install_dev
)

echo "Installed static OpenSSL ${OPENSSL_VERSION} into ${PREFIX}"
