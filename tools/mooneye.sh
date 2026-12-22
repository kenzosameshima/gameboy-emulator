#!/usr/bin/env bash
#
# Runs the Mooneye test suite's ROMs that apply to one console through rom_test
# and compares the result with the failures this emulator is known to have.
#
# Usage: tools/mooneye.sh dmg|cgb [rom_test binary]
#
#   dmg   a DMG with a CPU revision A, B or C
#   cgb   a Game Boy Color with a CPU CGB C. Adds the suite's misc directory,
#         which has the ROMs for consoles after the DMG and SGB
#
# The binary is build/rom_test if none is given.
#
# The suite is downloaded once into roms/mooneye/ (ignored by git), from a
# fixed release and checked against a SHA-256, so every run sees the same
# ROMs. Needs bash, curl, tar and sha256sum.
#
# tools/mooneye-expected-failures.txt (tools/mooneye-cgb-expected-failures.txt
# for the CGB) lists the ROMs that are known to fail, one path per line
# relative to the suite (# starts a comment). The script
# exits 1 only when a ROM fails that is not on the list, so a regression
# shows up while known gaps do not; a listed ROM that now passes is
# reported so the line can be removed.
#
# Environment:
#   MOONEYE_DIR     where the suite lives (default roms/mooneye)
#   MOONEYE_CYCLES  T-cycle budget per ROM (default 40000000)
#   MOONEYE_UPDATE  set to 1 to delete ROMs that now pass from the
#                   expected-failures list
#   MOONEYE_UPDATE  set to 1 to delete ROMs that now pass from the
#                   expected-failures list

set -u

VERSION="mts-20260714-0944-31510e1"
URL="https://gekkio.fi/files/mooneye-test-suite/$VERSION/$VERSION.tar.gz"
SHA256="5f0694e4e9e58441db23ff057a5ab681870d4cfaed91267e99885936db8e6f1d"

root="$(cd "$(dirname "$0")/.." && pwd)"
model="${1:-}"
rom_test="${2:-$root/build/rom_test}"
dir="${MOONEYE_DIR:-$root/roms/mooneye}"
cycles="${MOONEYE_CYCLES:-40000000}"
suite="$dir/$VERSION"

case "$model" in
    dmg)
        label="DMG"
        expected_name="mooneye-expected-failures.txt"
        rom_dirs=("$suite/acceptance" "$suite/emulator-only")
        ;;
    cgb)
        label="CGB"
        expected_name="mooneye-cgb-expected-failures.txt"
        rom_dirs=("$suite/acceptance" "$suite/emulator-only" "$suite/misc")
        ;;
    *)
        echo "Usage: $0 dmg|cgb [rom_test binary]" >&2
        exit 2
        ;;
esac

expected_file="$root/tools/$expected_name"

if [ ! -x "$rom_test" ]; then
    echo "rom_test not found at $rom_test (build it with: make build/rom_test)" >&2
    exit 2
fi

fetch() {
    local archive
    archive="$(mktemp)"

    echo "Downloading $VERSION ..."
    if ! curl -fsSL -o "$archive" "$URL"; then
        echo "Download failed: $URL" >&2
        rm -f "$archive"
        exit 2
    fi

    if [ "$(sha256sum "$archive" | cut -d' ' -f1)" != "$SHA256" ]; then
        echo "Checksum mismatch for $URL" >&2
        rm -f "$archive"
        exit 2
    fi

    mkdir -p "$dir"
    tar -xzf "$archive" -C "$dir"
    rm -f "$archive"
}

[ -d "$suite" ] || fetch

# A ROM named NAME-SUFFIX.gb targets specific hardware, and one without a
# suffix all of it. The suite's README gives the suffixes: model names (dmg,
# mgb, sgb, sgb2, cgb, agb, ags), with the CPU revisions if not all of them
# (cgb0, cgbABCDE), and groups of models: G is dmg and mgb, S is sgb and sgb2,
# C is cgb, agb and ags, A is agb and ags.
applies_to_model() {
    local name="${1%.gb}"

    case "$name" in
        *-*)
            case "$model:${name##*-}" in
                dmg:GS|dmg:dmgABC|dmg:dmgABCmgb) return 0 ;;
                cgb:C|cgb:cgb|cgb:cgbABCDE) return 0 ;;
                *) return 1 ;;
            esac
            ;;
        *) return 0 ;;
    esac
}

declare -A expected
if [ -f "$expected_file" ]; then
    while IFS= read -r line; do
        line="${line%%#*}"
        line="$(echo "$line" | tr -d '\r' | xargs)"
        [ -n "$line" ] && expected["$line"]=1
    done < "$expected_file"
fi

passed=0
failed=0
unexpected_failures=()
unexpected_passes=()

while IFS= read -r rom; do
    rel="${rom#"$suite"/}"

    applies_to_model "$(basename "$rom")" || continue

    result="$("$rom_test" "$rom" "$cycles" --model "$model" 2>&1 | head -1)"

    case "$result" in
        "[PASS]"*)
            passed=$((passed + 1))
            if [ -n "${expected[$rel]+x}" ]; then
                unexpected_passes+=("$rel")
            fi
            ;;
        *)
            failed=$((failed + 1))
            verdict="${result%%]*}"
            verdict="${verdict#[}"
            if [ -z "${expected[$rel]+x}" ]; then
                unexpected_failures+=("$rel ($verdict)")
            fi
            ;;
    esac
done < <(find "${rom_dirs[@]}" -name '*.gb' | sort)

total=$((passed + failed))

echo "Mooneye $VERSION, $label ROMs: $passed of $total pass"

if [ "${#unexpected_passes[@]}" -ne 0 ]; then
    echo
    echo "Now passing, remove from tools/$expected_name:"
    printf '  %s\n' "${unexpected_passes[@]}"

    if [ "${MOONEYE_UPDATE:-0}" = 1 ]; then
        for rel in "${unexpected_passes[@]}"; do
            grep -vxF "$rel" "$expected_file" > "$expected_file.new"
            mv "$expected_file.new" "$expected_file"
        done
        echo "Removed them from the list."
    fi
fi

if [ "${#unexpected_failures[@]}" -ne 0 ]; then
    echo
    echo "Not on the expected-failures list:"
    printf '  %s\n' "${unexpected_failures[@]}"
    exit 1
fi

exit 0
