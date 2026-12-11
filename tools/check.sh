#!/usr/bin/env bash
# Builds the image, checks the kernel rules that the compiler does not, then
# boots the image and runs the regression programs.
#
#   tools/check.sh                    # build, check, every regression test
#   tools/check.sh --no-build         # check and test what is already built
#   tools/check.sh --no-test          # build and check only
#   tools/check.sh -- --net systest   # arguments after -- go to run_regressions.py
#
# The kernel checks:
#   - the BIOS image ends at or below 0x90000 and the UEFI image at or below 0x180000;
#   - the UEFI kernel ELF has no SSE register use (xmm);
#   - the kernel has no 64-bit division helpers (__udivdi3 and friends).
# The build runs in a systemd scope capped at CHECK_MEMORY_MAX (default 8G)
# when systemd-run is available. The exit status is non-zero on any failure.

set -u
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT" || exit 1

build=1
test=1
reg_args=()
while [ $# -gt 0 ]; do
    case "$1" in
        --no-build) build=0 ;;
        --no-test) test=0 ;;
        --) shift; reg_args=("$@"); break ;;
        -h|--help) sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "check.sh: unknown option $1" >&2; exit 2 ;;
    esac
    shift
done

failed=0
fail() { echo "FAIL: $*"; failed=$((failed + 1)); }
pass() { echo "ok:   $*"; }

if [ "$build" = 1 ]; then
    echo "== build"
    cap=()
    if command -v systemd-run >/dev/null 2>&1; then
        cap=(systemd-run --user --scope -q -p "MemoryMax=${CHECK_MEMORY_MAX:-8G}" -p MemorySwapMax=0)
    fi
    if ! "${cap[@]}" make; then
        echo "FAIL: make"
        exit 1
    fi
fi

echo "== kernel"
symbol() { # map-file or nm value of symbol $2 in $1, as a number
    local v
    v=$(nm "$1" 2>/dev/null | awk -v s="$2" '$3 == s { print $1; exit }')
    [ -n "$v" ] && echo $((16#$v))
}
bios_end=$(awk '$NF == "=" && $(NF-1) == "_kernel_end" { print $1; exit }
                $5 == "_kernel_end" { print $1; exit }' bin/kernel.map 2>/dev/null)
if [ -n "$bios_end" ]; then
    bios_end=$((16#$bios_end))
    if [ "$bios_end" -le $((0x90000)) ]; then pass "BIOS kernel ends at $(printf 0x%X "$bios_end") (limit 0x90000)"
    else fail "BIOS kernel ends at $(printf 0x%X "$bios_end"), past 0x90000"; fi
else
    fail "no _kernel_end in bin/kernel.map"
fi
uefi_end=$(symbol bin/KERNEL.ELF _kernel_end)
if [ -n "$uefi_end" ]; then
    if [ "$uefi_end" -le $((0x180000)) ]; then pass "UEFI kernel ends at $(printf 0x%X "$uefi_end") (limit 0x180000)"
    else fail "UEFI kernel ends at $(printf 0x%X "$uefi_end"), past 0x180000"; fi
else
    fail "no _kernel_end in bin/KERNEL.ELF"
fi
disasm=$(objdump -d bin/KERNEL.ELF 2>/dev/null)
xmm=$(grep -c xmm <<<"$disasm")
if [ "$xmm" = 0 ]; then pass "no xmm use in the kernel"; else fail "$xmm kernel instructions use xmm registers"; fi
div64=$(grep -cE "call.*<__(u)?(div|mod|divmod)di4?3>" <<<"$disasm")
if [ "$div64" = 0 ]; then pass "no 64-bit division in the kernel"; else fail "$div64 calls to 64-bit division helpers"; fi

if [ "$test" = 1 ]; then
    echo "== regressions"
    if ! python3 tests/qemu/run_regressions.py "${reg_args[@]}"; then
        fail "tests/qemu/run_regressions.py"
    fi
    if [ ${#reg_args[@]} = 0 ]; then # the whole set: also restart, power off and FFmpeg
        echo "== power"
        python3 tests/qemu/test_power.py || fail "tests/qemu/test_power.py"
        if [ -x toolchain/ports-root/usr/bin/ffmpeg ]; then
            echo "== ffmpeg"
            python3 tests/qemu/test_ffmpeg.py || fail "tests/qemu/test_ffmpeg.py"
        fi
    fi
fi

echo "== $failed failure(s)"
[ "$failed" = 0 ]
