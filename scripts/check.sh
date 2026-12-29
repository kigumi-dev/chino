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

need_nix=0
if [[ -z "${KIGUMI_CFLAGS+x}" ]] && ! pkg-config --exists gtk4 libadwaita-1 Qt6Widgets 2>/dev/null; then
    need_nix=1
fi
if ! command -v xvfb-run >/dev/null 2>&1; then
    need_nix=1
fi
if [[ "$need_nix" -eq 1 && -z "${CHINO_CHECK_NIX:-}" ]]; then
    if command -v nix-shell >/dev/null 2>&1; then
        export CHINO_CHECK_NIX=1
        export CHINO_CHECK_KIGUMI="$KIGUMI_BIN"
        export CHINO_CHECK_SCRIPT="$ROOT/scripts/check.sh"
        exec nix-shell -p pkg-config gtk4 libadwaita qt6.qtbase xvfb-run --run 'exec "$CHINO_CHECK_SCRIPT"'
    fi
    echo "check.sh: gtk4, libadwaita-1, Qt6Widgets and xvfb-run are required" >&2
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

examples=(counter embed_demo todo filebrowser)
for example in "${examples[@]}"; do
    local_file="examples/$example/mod.local.kg"
    if [[ ! -f "$local_file" ]]; then
        printf 'Replace {\n    name: "github.com/kigumi-dev/chino"\n    path: "../.."\n}\n' >"$local_file"
        created_locs+=("$local_file")
    fi
done

check_embedder_symbols() {
    local mod="$1"
    local want="$tmp/embed-symbols.want"
    local got="$tmp/embed-symbols.got"
    grep -oE 'fn kg_tk_[a-z0-9_]+' embed/bindings.kg | awk '{print $2}' | sort -u >"$want"
    grep -oE 'symbol: "kg_tk_[a-z0-9_]+"' "$mod" | cut -d'"' -f2 | sort -u >"$got"
    if ! diff -u "$want" "$got" >"$tmp/embed-symbols.diff"; then
        echo "check.sh: Embedder symbols in $mod do not match embed/bindings.kg" >&2
        cat "$tmp/embed-symbols.diff" >&2
        exit 1
    fi
}

manifest_for_package() {
    local dir="$1"
    while [[ -n "$dir" ]]; do
        if [[ -f "$dir/mod.kg" ]]; then
            printf '%s\n' "$dir/mod.kg"
            return
        fi
        if [[ "$dir" == "." || "$dir" == "/" ]]; then
            break
        fi
        dir="$(dirname "$dir")"
    done
    printf '%s\n' ""
}

for package_dir in examples/*/ tools/*/; do
    [[ -d "$package_dir" ]] || continue
    package_dir="${package_dir%/}"
    manifest="$(manifest_for_package "$package_dir")"
    [[ -n "$manifest" ]] || continue
    if grep -q '^Embedder ' "$manifest" || grep -Rq --include='*.kg' 'github.com/kigumi-dev/chino/embed' "$package_dir"; then
        check_embedder_symbols "$manifest"
    fi
done

check_public_docs() {
    local report="$tmp/public-docs.log"
    if ! awk '
        function bracketDelta(s,    i, c, n) {
            n = 0
            for (i = 1; i <= length(s); i++) {
                c = substr(s, i, 1)
                if (c == "(" || c == "[") n++
                else if (c == ")" || c == "]") n--
            }
            return n
        }
        function lineContinues(s, depth) {
            return depth > 0 || s ~ /(->|,)[[:space:]]*$/ || s ~ /\([[:space:]]*$/
        }
        FNR == 1 { pending = 0; in_iface = 0; bare_pub = 0; header_open = 0; item_open = 0; depth = 0 }
        /^[[:space:]]*\/\/\// { pending = 1; bare_pub = 0; next }
        /^[[:space:]]*@[A-Za-z_]/ && pending { next }
        /^[[:space:]]*$/ {
            if (!item_open) pending = 0
            bare_pub = 0
            next
        }
        !in_iface && ($0 ~ /^[[:space:]]*pub[[:space:]]*$/ || $0 ~ /^[[:space:]]*pub[[:space:](]/) {
            if (!pending) {
                if ($0 ~ /^[[:space:]]*pub[[:space:]]*$/) {
                    print FILENAME ":" FNR ": bare pub lacks a /// doc comment: " $0
                } else {
                    print FILENAME ":" FNR ": public item lacks a /// doc comment: " $0
                }
                bad = 1
            }
            pending = 0
            bare_pub = ($0 ~ /^[[:space:]]*pub[[:space:]]*$/)
            if ($0 ~ /^[[:space:]]*pub[[:space:]]+interface[[:space:]]/) {
                in_iface = 1
                header_open = ($0 !~ /\{/) ? 1 : 0
            }
            next
        }
        bare_pub && /^[[:space:]]*interface[[:space:]]/ {
            in_iface = 1
            header_open = ($0 !~ /\{/) ? 1 : 0
            bare_pub = 0
            pending = 0
            next
        }
        in_iface {
            if (header_open) {
                if ($0 ~ /\{/) header_open = 0
                pending = 0
                next
            }
            if (/^[[:space:]]*}/) {
                in_iface = 0
                item_open = 0
                depth = 0
                pending = 0
                next
            }
            if (item_open) {
                depth += bracketDelta($0)
                if (!lineContinues($0, depth)) item_open = 0
                next
            }
            if (/^[[:space:]]*\/\//) {
                pending = 0
                next
            }
            if (!pending) {
                print FILENAME ":" FNR ": interface item lacks a /// doc comment: " $0
                bad = 1
            }
            pending = 0
            depth = bracketDelta($0)
            item_open = lineContinues($0, depth) ? 1 : 0
            next
        }
        { pending = 0; bare_pub = 0 }
        END { exit bad ? 1 : 0 }
    ' "${doc_sources[@]}" >"$report"; then
        cat "$report" >&2
        exit 1
    fi
}

check_example_public_api() {
    local example="$1"
    local report="$tmp/example-$example-check.log"
    if ! "$KIGUMI" check --format json "examples/$example" >"$report" 2>&1; then
        echo "check.sh: examples/$example uses a non-public or invalid symbol" >&2
        cat "$report" >&2
        exit 1
    fi
}

mapfile -t sources < <(find . -name '*.kg' -not -path './.git/*' | sort)
mapfile -t doc_sources < <(find . -name '*.kg' -not -path './.git/*' -not -name '*_test.kg' -not -name 'mod*.kg' -not -name 'build.kg' | sort)

check_public_docs

for example in counter embed_demo todo filebrowser; do
    check_example_public_api "$example"
done

"$KIGUMI" fmt --check "${sources[@]}"
"$KIGUMI" check --format json .
"$KIGUMI" check --format json --target x86_64-windows-gnu .
"$KIGUMI" test .
"$KIGUMI" test examples/todo
"$KIGUMI" test examples/filebrowser
check_inbox_panic() {
    local bin="$tmp/inbox-panic"
    local out="$tmp/inbox-panic.out"
    local err="$tmp/inbox-panic.err"
    if ! env -u KIGUMI_CFLAGS "$KIGUMI" build tools/inbox_panic -o "$bin" >"$tmp/inbox-panic.build" 2>&1; then
        echo "check.sh: failed to build the inbox panic probe" >&2
        cat "$tmp/inbox-panic.build" >&2
        exit 1
    fi
    local status=0
    "$bin" >"$out" 2>"$err" || status=$?
    if [[ "$status" -eq 0 ]]; then
        echo "check.sh: inbox panic probe exited successfully" >&2
        exit 1
    fi
    if ! grep -q "handler panic mid-drain" "$err" || ! grep -q "^handled 1$" "$out"; then
        echo "check.sh: inbox panic probe did not deliver value 1 then panic on value 2" >&2
        cat "$out" >&2
        cat "$err" >&2
        exit 1
    fi
    if grep -qE "^(handled 2|handled 3|drain returned)$" "$out"; then
        echo "check.sh: inbox panic probe continued draining after the handler panic" >&2
        cat "$out" >&2
        exit 1
    fi
}

check_inbox_panic

"$KIGUMI" build examples/counter -o "$tmp/counter"
"$KIGUMI" build examples/todo -o "$tmp/todo"
"$KIGUMI" build examples/filebrowser -o "$tmp/filebrowser"

adw_flags="$(pkg-config --cflags --libs gtk4 libadwaita-1)"
if ! KIGUMI_CFLAGS="$adw_flags" "$KIGUMI" build examples/todo -o "$tmp/todo-adw" >"$tmp/todo-adw.log" 2>&1; then
    echo "check.sh: adw-only todo build failed" >&2
    cat "$tmp/todo-adw.log" >&2
    exit 1
fi
if ! grep -q "native inputs:.*adw/native/adw_shim_linux.c" "$tmp/todo-adw.log"; then
    echo "check.sh: adw-only todo build did not select the adw shim" >&2
    cat "$tmp/todo-adw.log" >&2
    exit 1
fi
if grep -qE "native inputs:.*(qt/native|gtk/native)" "$tmp/todo-adw.log"; then
    echo "check.sh: adw-only todo build compiled an unused shim" >&2
    cat "$tmp/todo-adw.log" >&2
    exit 1
fi
if ldd "$tmp/todo-adw" | grep -q "Qt6"; then
    echo "check.sh: adw-only todo links Qt6" >&2
    exit 1
fi

launch_example() {
    local name="$1"
    local bin="$2"
    local log="$tmp/$name-launch.log"
    local status=0
    timeout --kill-after=1s 3s xvfb-run -a "$bin" >"$log" 2>&1 || status=$?
    if grep -q "panic:" "$log"; then
        echo "check.sh: $name panicked during launch" >&2
        cat "$log" >&2
        return 1
    fi
    if [[ "$status" -ne 124 ]]; then
        echo "check.sh: $name did not stay running for 3s (status $status)" >&2
        cat "$log" >&2
        return 1
    fi
}

launch_todo_background() {
    local log="$tmp/todo-background.log"
    local status=0
    env CHINO_TODO_SMOKE=1 timeout --kill-after=1s 5s xvfb-run -a "$1" >"$log" 2>&1 || status=$?
    if [[ "$status" -ne 0 ]]; then
        echo "check.sh: todo background Task did not seed and exit (status $status)" >&2
        cat "$log" >&2
        exit 1
    fi
    if grep -q "panic:" "$log"; then
        echo "check.sh: todo background Task panicked" >&2
        cat "$log" >&2
        exit 1
    fi
}

launch_example counter "$tmp/counter"
launch_example todo "$tmp/todo"
launch_todo_background "$tmp/todo"
launch_example filebrowser "$tmp/filebrowser"
env -u KIGUMI_CFLAGS "$KIGUMI" build --target arm-3ds examples/embed_demo -o "$tmp/embed_demo"
env -u KIGUMI_CFLAGS "$KIGUMI" build --target arm-3ds examples/filebrowser -o "$tmp/filebrowser-3ds"

build_embed_archive() {
    local example="$1"
    local label="$2"
    shift 2
    local out="$tmp/${example}-${label}.a"
    local log="$tmp/${example}-${label}.build.log"
    if ! env -u KIGUMI_CFLAGS "$KIGUMI" build --offline "$@" "examples/$example" -o "$out" >"$log" 2>&1; then
        echo "check.sh: embed archive build failed: examples/$example $label" >&2
        cat "$log" >&2
        exit 1
    fi
    if [[ ! -s "$out" ]]; then
        echo "check.sh: embed archive build produced no archive: examples/$example $label" >&2
        cat "$log" >&2
        exit 1
    fi
}

for example in embed_demo todo filebrowser; do
    if ! grep -q '^Embedder ' "examples/$example/mod.kg"; then
        continue
    fi
    build_embed_archive "$example" arm-3ds --target arm-3ds --sys sdk
    build_embed_archive "$example" aarch64-switch --target aarch64-switch --sys sdk
    build_embed_archive "$example" arm-vita --target arm-vita --sys sdk
    build_embed_archive "$example" sys-none --sys none
done
