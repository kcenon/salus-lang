#!/usr/bin/env sh
set -eu

usage() {
    cat <<'EOF'
Usage: ./install.sh [--prefix DIR] [--uninstall] [-h|--help]

Installs the Salus CLI binary, static runtime archive, standard library,
C ABI headers, and IDE templates/VSIX assets into PREFIX (default: $HOME/.local).

Options:
  --prefix DIR    Install into DIR/bin, DIR/lib/salus, and DIR/share/salus
  --uninstall     Remove files previously installed under PREFIX
  -h, --help      Show this help message
EOF
}

PREFIX="${PREFIX:-${HOME:-/usr/local}/.local}"
UNINSTALL=0

while [ $# -gt 0 ]; do
    case "$1" in
        --prefix)
            if [ $# -lt 2 ]; then
                printf 'install.sh: --prefix requires a directory argument\n' >&2
                exit 2
            fi
            PREFIX="$2"
            shift 2
            ;;
        --prefix=*)
            PREFIX="${1#--prefix=}"
            shift
            ;;
        --uninstall)
            UNINSTALL=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            printf 'install.sh: unknown option: %s\n' "$1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

case "$PREFIX" in
    "")
        printf 'install.sh: --prefix cannot be empty\n' >&2
        exit 2
        ;;
esac

if [ "$UNINSTALL" -eq 1 ]; then
    rm -f "$PREFIX/bin/salus" "$PREFIX/lib/salus/libsalus_rt.a"
    rm -rf "$PREFIX/share/salus"
    if [ -d "$PREFIX/lib/salus" ]; then
        rmdir "$PREFIX/lib/salus" 2>/dev/null || true
    fi
    printf 'Removed Salus toolchain from %s\n' "$PREFIX"
    exit 0
fi

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)"

for req in \
    "$SCRIPT_DIR/bin/salus" \
    "$SCRIPT_DIR/bin/libsalus_rt.a" \
    "$SCRIPT_DIR/share/salus/stdlib/salus/strings.sal" \
    "$SCRIPT_DIR/share/salus/runtime/abi" \
    "$SCRIPT_DIR/LICENSE" \
    "$SCRIPT_DIR/NOTICE" \
    "$SCRIPT_DIR/TRADEMARKS.md" \
    "$SCRIPT_DIR/THIRD-PARTY-NOTICES.txt"
do
    if [ ! -e "$req" ]; then
        printf 'install.sh: incomplete release archive; missing %s\n' "$req" >&2
        exit 1
    fi
done

mkdir -p "$PREFIX/bin" "$PREFIX/lib/salus" "$PREFIX/share/salus/stdlib" "$PREFIX/share/salus/runtime" "$PREFIX/share/salus/licenses"

cp "$SCRIPT_DIR/bin/salus" "$PREFIX/bin/salus"
chmod 0755 "$PREFIX/bin/salus"

cp "$SCRIPT_DIR/bin/libsalus_rt.a" "$PREFIX/lib/salus/libsalus_rt.a"
chmod 0644 "$PREFIX/lib/salus/libsalus_rt.a"

rm -rf "$PREFIX/share/salus/stdlib/salus" "$PREFIX/share/salus/runtime/abi"
cp -R "$SCRIPT_DIR/share/salus/stdlib/salus" "$PREFIX/share/salus/stdlib/salus"
cp -R "$SCRIPT_DIR/share/salus/runtime/abi" "$PREFIX/share/salus/runtime/abi"

if [ -d "$SCRIPT_DIR/share/salus/vscode" ]; then
    rm -rf "$PREFIX/share/salus/vscode"
    cp -R "$SCRIPT_DIR/share/salus/vscode" "$PREFIX/share/salus/vscode"
fi

INSTALLED_VSIX=""
if [ -d "$SCRIPT_DIR/editors/vscode" ]; then
    for vsix in "$SCRIPT_DIR/editors/vscode/"*.vsix; do
        if [ -f "$vsix" ]; then
            mkdir -p "$PREFIX/share/salus/editors/vscode"
            base_vsix="$(basename -- "$vsix")"
            cp "$vsix" "$PREFIX/share/salus/editors/vscode/$base_vsix"
            INSTALLED_VSIX="$PREFIX/share/salus/editors/vscode/$base_vsix"
        fi
    done
fi

if [ -f "$SCRIPT_DIR/VERSION" ]; then
    cp "$SCRIPT_DIR/VERSION" "$PREFIX/share/salus/VERSION"
fi

for doc in LICENSE NOTICE TRADEMARKS.md THIRD-PARTY-NOTICES.txt; do
    cp "$SCRIPT_DIR/$doc" "$PREFIX/share/salus/licenses/$doc"
    chmod 0644 "$PREFIX/share/salus/licenses/$doc"
done

"$PREFIX/bin/salus" --version >/dev/null
printf 'module _install_check;\nimport salus.strings;\nfn main() { let _ = strings::len("ok"); }\n' \
    | "$PREFIX/bin/salus" check --stdin _install_check.sal

printf 'Installed Salus to %s\n' "$PREFIX"
printf '  binary:  %s\n' "$PREFIX/bin/salus"
printf '  runtime: %s\n' "$PREFIX/lib/salus/libsalus_rt.a"
printf '  stdlib:  %s\n' "$PREFIX/share/salus/stdlib"

case ":${PATH:-}:" in
    *":$PREFIX/bin:"*) ;;
    *)
        printf '\nAdd Salus to your PATH before running `salus`:\n'
        printf '  export PATH="%s/bin:$PATH"\n' "$PREFIX"
        ;;
esac

if [ -n "$INSTALLED_VSIX" ]; then
    printf '\nBundled IDE extension (.vsix):\n'
    printf '  code --install-extension "%s"\n' "$INSTALLED_VSIX"
    printf '  agy --install-extension "%s"\n' "$INSTALLED_VSIX"
fi
