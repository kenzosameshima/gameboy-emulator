#!/usr/bin/env bash
#
# Runs ROM suites from the Game Boy test ROM collection
# (https://github.com/c-sp/game-boy-test-roms, MIT licence) through rom_test or
# screen_test and compares the results with the failures this emulator is
# known to have.
#
# Usage: tools/testroms.sh <suite> [runner binary [screenshot runner]]
#
# Without a runner binary, the one named for the suite below is used, taken
# from the repository root. Only the age suites need both runners.
#
# Suites:
#   microtest   the gbmicrotest ROMs, checked on a real DMG. Each leaves a
#               verdict in high RAM (0x01 at FF82 for a pass, 0xFF for a
#               failure). A few dozen are visual and never give a verdict, so
#               they are listed as failing and stay that way.
#               Runner: build/rom_test.
#   mealybug    the mealybug tearoom PPU tests that have a DMG screenshot:
#               each runs to LD B,B and the picture must match the screenshot
#               pixel for pixel. Runner: build/screen_test.
#   blargg      the Blargg ROMs that show their result on screen (halt_bug,
#               oam_bug) or in timing (instr_timing, mem_timing-2), compared
#               with their screenshots. Runner: build/screen_test.
#   cgb-acid2   the two acid2 ROMs on a Game Boy Color, each run to LD B,B:
#               cgb-acid2 for CGB mode, and dmg-acid2 for compatibility mode
#               with the colours the boot ROM gives a game it does not know.
#               Every colour must match exactly. Runner: build/screen_test.
#   mealybug-cgb  the mealybug PPU tests that have a picture of a CPU CGB C, on
#               that model. The ROMs have no CGB flag, so they show
#               compatibility mode. Every colour must match exactly.
#               Runner: build/screen_test.
#   blargg-cgb  Blargg's ROMs for a Game Boy Color, compared with their CGB
#               pictures: interrupt_time, which measures how long an interrupt
#               takes at both CPU speeds and so needs the speed switch, and
#               cgb_sound, twelve tests of what a CGB's sound does, some of it
#               unlike a DMG's. Runner: build/screen_test.
#   mealybug-dma  mealybug's two ROMs for the CGB's VRAM DMA, checked on real
#               consoles: when a block is copied and what it costs at both CPU
#               speeds (hdma_timing-C), and what HALT does to it
#               (hdma_during_halt-C). They send their verdict over the serial
#               port as the Mooneye ROMs do. Runner: build/rom_test.
#   strikethrough  Hacktix's strikethrough.gb, which draws a line while an OAM
#               DMA runs, compared with its picture. Runner: build/screen_test.
#   strikethrough-cgb  the same on a Game Boy Color.
#   age         the AGE test ROMs verified on a DMG CPU C. Most run to LD B,B
#               and leave their verdict in the registers (3 5 8 13 21 34 in B,
#               C, D, E, H and L for a pass); the m3-bg ROMs are compared with
#               their pictures. Runners: build/rom_test and build/screen_test.
#   age-cgb     the same, those verified on a CPU CGB C, on a Game Boy Color.
#
# The suites with cgb in the name and mealybug-dma run on a Game Boy Color, the
# others on a DMG.
#
# The collection is downloaded once into roms/testroms/ (ignored by git), from
# a fixed release and checked against a SHA-256, so every run sees the same
# ROMs. A copy that lacks a directory the suite needs, because it was made
# before the suite was added, is downloaded again to complete it. Needs bash,
# curl, unzip and sha256sum.
#
# tools/<suite>-expected-failures.txt lists the ROMs that are known to fail,
# one path per line relative to the release (# starts a comment). The script
# exits 1 only when a ROM fails that is not on the list, so a regression shows
# up while known gaps do not; a listed ROM that now passes is reported so the
# line can be removed.
#
# Environment:
#   TESTROMS_DIR     where the collection lives (default roms/testroms)
#   TESTROMS_CYCLES  T-cycle budget per ROM (default: the suite's own)
#   TESTROMS_UPDATE  set to 1 to delete ROMs that now pass from the
#                    expected-failures list

set -u

VERSION="v7.0"
URL="https://github.com/c-sp/game-boy-test-roms/releases/download/$VERSION/game-boy-test-roms-$VERSION.zip"
SHA256="b9a9d7a1075aa35a3d07c07c34974048672d8520dca9e07a50178f5860c3832c"

root="$(cd "$(dirname "$0")/.." && pwd)"
suite_name="${1:-}"
runner="${2:-}"
# Set only by the suites that need both runners.
screen_runner=""
dir="${TESTROMS_DIR:-$root/roms/testroms}"
release="$dir/$VERSION"
model=dmg

case "$suite_name" in
    microtest)
        rom_dirs=(gbmicrotest)
        runner="${runner:-$root/build/rom_test}"
        ;;
    mealybug)
        rom_dirs=(mealybug-tearoom-tests)
        runner="${runner:-$root/build/screen_test}"
        ;;
    mealybug-cgb)
        rom_dirs=(mealybug-tearoom-tests)
        runner="${runner:-$root/build/screen_test}"
        model=cgb
        ;;
    blargg)
        rom_dirs=(blargg)
        runner="${runner:-$root/build/screen_test}"
        ;;
    cgb-acid2)
        rom_dirs=(cgb-acid2 dmg-acid2)
        runner="${runner:-$root/build/screen_test}"
        model=cgb
        ;;
    blargg-cgb)
        rom_dirs=(blargg)
        runner="${runner:-$root/build/screen_test}"
        model=cgb
        ;;
    mealybug-dma)
        rom_dirs=(mealybug-tearoom-tests/dma)
        runner="${runner:-$root/build/rom_test}"
        model=cgb
        ;;
    strikethrough)
        rom_dirs=(strikethrough)
        runner="${runner:-$root/build/screen_test}"
        ;;
    strikethrough-cgb)
        rom_dirs=(strikethrough)
        runner="${runner:-$root/build/screen_test}"
        model=cgb
        ;;
    age)
        rom_dirs=(age-test-roms)
        runner="${runner:-$root/build/rom_test}"
        screen_runner="${3:-$root/build/screen_test}"
        ;;
    age-cgb)
        rom_dirs=(age-test-roms)
        runner="${runner:-$root/build/rom_test}"
        screen_runner="${3:-$root/build/screen_test}"
        model=cgb
        ;;
    *)
        echo "Usage: $0 microtest|mealybug|mealybug-cgb|blargg|cgb-acid2|blargg-cgb|mealybug-dma|strikethrough|strikethrough-cgb|age|age-cgb [runner binary [screenshot runner]]" >&2
        exit 2
        ;;
esac

expected_file="$root/tools/$suite_name-expected-failures.txt"

for binary in "$runner" ${screen_runner:+"$screen_runner"}; do
    if [ ! -x "$binary" ]; then
        echo "runner not found at $binary (build it with make)" >&2
        exit 2
    fi
done

fetch() {
    local archive
    archive="$(mktemp)"

    echo "Downloading game-boy-test-roms $VERSION ..."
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

    mkdir -p "$release"
    # Only the suites run here: name them one by one, since unzip's wildcards
    # do not reliably cross directory levels.
    unzip -Z1 "$archive" |
        grep -E '^(gbmicrotest|mealybug-tearoom-tests|blargg|cgb-acid2|dmg-acid2|age-test-roms|strikethrough)/' |
        tr '\n' '\0' |
        xargs -0 unzip -q -o "$archive" -d "$release"
    rm -f "$archive"
}

for rom_dir in "${rom_dirs[@]}"; do
    if [ ! -d "$release/$rom_dir" ]; then
        fetch
        break
    fi
done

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

cycle_args=()
[ -n "${TESTROMS_CYCLES:-}" ] && cycle_args=("${TESTROMS_CYCLES}")

# The AGE ROMs for one console. A name lists the chip revisions a ROM or a
# picture was verified on: dmgC is a DMG CPU C, cgb and then letters with a C
# a CPU CGB C, ncm the same for a game without CGB support. A picture is named
# for its ROM with that list added.
list_age_roms() {
    local verified="$1" rom ref

    find "$release/age-test-roms" -name '*.gb' | sort |
        grep -E -- "-($verified)[^/]*$" |
        sed 's/$/||--registers/'

    find "$release/age-test-roms" -name 'm3-bg-*.png' | sort |
        grep -E -- "-($verified)[A-Z]*\.png$" |
        while IFS= read -r ref; do
            rom="${ref%-*}.gb"
            echo "$rom|$ref|"
        done
}

# Prints "rom|reference|extra arguments", one ROM per line. A ROM with a
# reference is compared with that picture; one without judges itself.
list_roms() {
    case "$suite_name" in
        microtest)
            find "$release/gbmicrotest" -name '*.gb' | sort | sed 's/$/||/'
            ;;
        mealybug)
            local rom base ref
            for rom in "$release/mealybug-tearoom-tests"/ppu/*.gb; do
                base="${rom%.gb}"
                ref="${base}_dmg_blob.png"
                [ -f "$ref" ] || ref="${base}_dmg_b.png"
                # Tests for the CGB alone have no DMG screenshot.
                [ -f "$ref" ] && echo "$rom|$ref|"
            done
            ;;
        mealybug-cgb)
            local ref
            for ref in "$release/mealybug-tearoom-tests"/ppu/*_cgb_c.png; do
                echo "${ref%_cgb_c.png}.gb|$ref|"
            done
            ;;
        blargg)
            local b="$release/blargg"
            echo "$b/halt_bug.gb|$b/halt_bug-dmg-cgb.png|--frames 150"
            echo "$b/instr_timing/instr_timing.gb|$b/instr_timing/instr_timing-dmg-cgb.png|--frames 150"
            echo "$b/mem_timing-2/mem_timing.gb|$b/mem_timing-2/mem_timing-dmg-cgb.png|--frames 300"
            echo "$b/oam_bug/oam_bug.gb|$b/oam_bug/oam_bug-dmg.png|--frames 1500"
            ;;
        cgb-acid2)
            echo "$release/cgb-acid2/cgb-acid2.gbc|$release/cgb-acid2/cgb-acid2.png|"
            echo "$release/dmg-acid2/dmg-acid2.gb|$release/dmg-acid2/dmg-acid2-cgb.png|"
            ;;
        blargg-cgb)
            local i="$release/blargg/interrupt_time"
            local s="$release/blargg/cgb_sound"
            echo "$i/interrupt_time.gb|$i/interrupt_time-cgb.png|--frames 120"
            # The collection gives it 37 seconds, 2210 frames.
            echo "$s/cgb_sound.gb|$s/cgb_sound-cgb.png|--frames 2400"
            ;;
        mealybug-dma)
            find "$release/mealybug-tearoom-tests/dma" -name '*.gb' | sort |
                sed 's/$/||/'
            ;;
        strikethrough|strikethrough-cgb)
            local t="$release/strikethrough/strikethrough"
            # The collection gives it half a second.
            echo "$t.gb|$t-$model.png|--frames 30"
            ;;
        age)
            list_age_roms 'dmgC'
            ;;
        age-cgb)
            list_age_roms '(dmgC-)?(cgb|ncm)[A-Z]*C'
            ;;
    esac
}

while IFS='|' read -r rom reference extra; do
    rel="${rom#"$release"/}"

    if [ "$suite_name" = microtest ]; then
        result="$("$runner" "$rom" ${cycle_args[@]+"${cycle_args[@]}"} --microtest --model "$model" 2>&1 | head -1)"
    elif [ -z "$reference" ]; then
        # shellcheck disable=SC2086
        result="$("$runner" "$rom" ${cycle_args[@]+"${cycle_args[@]}"} $extra --model "$model" 2>&1 | head -1)"
    else
        # shellcheck disable=SC2086
        result="$("${screen_runner:-$runner}" "$rom" "$reference" $extra --model "$model" 2>&1 | head -1)"
    fi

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
done < <(list_roms)

total=$((passed + failed))

if [ "$total" -eq 0 ]; then
    echo "No ROMs found for $suite_name in $release" >&2
    exit 2
fi

echo "$suite_name $VERSION: $passed of $total pass"

if [ "${#unexpected_passes[@]}" -ne 0 ]; then
    echo
    echo "Now passing, remove from tools/$suite_name-expected-failures.txt:"
    printf '  %s\n' "${unexpected_passes[@]}"

    if [ "${TESTROMS_UPDATE:-0}" = 1 ]; then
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
