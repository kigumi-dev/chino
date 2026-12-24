#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

KIGUMI="${KIGUMI:-kigumi}"
KIGUMI_BIN="$(command -v "$KIGUMI" || true)"
if [[ -z "$KIGUMI_BIN" ]]; then
    echo "check.sh: kigumi binary not found: $KIGUMI" >&2
    exit 127
fi

if [[ -z "${KIGUMI_CFLAGS+x}" && -z "${CHINO_CHECK_NIX:-}" ]] &&
    ! pkg-config --exists gtk4 libadwaita-1 Qt6Widgets 2>/dev/null; then
    if command -v nix-shell >/dev/null 2>&1; then
        export CHINO_CHECK_NIX=1
        export CHINO_CHECK_KIGUMI="$KIGUMI_BIN"
        export CHINO_CHECK_SCRIPT="$ROOT/scripts/check.sh"
        exec nix-shell -p pkg-config gtk4 libadwaita qt6.qtbase --run 'exec "$CHINO_CHECK_SCRIPT"'
    fi
    echo "check.sh: gtk4, libadwaita-1 and Qt6Widgets pkg-config files are required" >&2
    exit 1
fi

if [[ -n "${CHINO_CHECK_KIGUMI:-}" ]]; then
    KIGUMI="$CHINO_CHECK_KIGUMI"
else
    KIGUMI="$KIGUMI_BIN"
fi

if [[ -z "${KIGUMI_CFLAGS+x}" ]]; then
    KIGUMI_CFLAGS="$(pkg-config --cflags --libs gtk4 libadwaita-1 Qt6Widgets)"
    export KIGUMI_CFLAGS
fi

tmp="$(mktemp -d)"
created_locs=()
cleanup() {
    rm -rf "$tmp"
    local f
    for f in "${created_locs[@]}"; do
        rm -f "$f"
    done
}
trap cleanup EXIT

examples=(counter embed_demo todo)
for example in "${examples[@]}"; do
    local_file="examples/$example/mod.local.kg"
    if [[ ! -f "$local_file" ]]; then
        printf 'Replace {\n    name: "github.com/kigumi-dev/chino"\n    path: "../.."\n}\n' >"$local_file"
        created_locs+=("$local_file")
    fi
done

mapfile -t sources < <(find . -name '*.kg' -not -path './.git/*' | sort)
"$KIGUMI" fmt --check "${sources[@]}"
"$KIGUMI" check --format json .
"$KIGUMI" check --format json --target x86_64-windows-gnu .
"$KIGUMI" test .
"$KIGUMI" build examples/counter -o "$tmp/counter"
"$KIGUMI" build examples/todo -o "$tmp/todo"
env -u KIGUMI_CFLAGS "$KIGUMI" build --target arm-3ds examples/embed_demo -o "$tmp/embed_demo"
