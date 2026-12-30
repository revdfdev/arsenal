#!/usr/bin/env bash
# Runs the compiler and every working test program under the sanitizers:
# AddressSanitizer, LeakSanitizer and UndefinedBehaviorSanitizer for all of
# them, ThreadSanitizer for those that start tasks.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p tests/.tmp # for the files that tests write

JOBS="${JOBS:-4}"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
FAIL=0

report() { # name, file with one line per problem
    if [ -s "$2" ]; then
        echo "FAIL $1"
        cat "$2"
        FAIL=1
    else
        echo "PASS $1"
    fi
}

flags="-fno-lto -U_FORTIFY_SOURCE"
printf '#!/bin/sh\nexec cc "$@" %s -fsanitize=address,undefined\n' "$flags" > "$work/asan"
printf '#!/bin/sh\nexec cc "$@" %s -fsanitize=thread\n' "$flags" > "$work/tsan"
chmod +x "$work/asan" "$work/tsan"
export UBSAN_OPTIONS=halt_on_error=1

cc -std=c11 -g -O1 -fsanitize=address,undefined src/*.c -o "$work/arsenal" -pthread

# The compiler. It does not free everything before it ends, so leaks are left out.
check_compiler() {
    local out
    out=$(ASAN_OPTIONS=detect_leaks=0 "$1/arsenal" emit "$2" 2>&1 >/dev/null) || true
    if grep -qaE 'Sanitizer|runtime error:' <<< "$out"; then echo "$2: $out"; fi
}

# Loops that only repeat the same work are shortened: they are slow here.
check_program() {
    local program="$1/$3.$(basename "$2" .ars)"
    sed -E 's/< (1000000|300000)\b/< 5000/' "$2" > "$program.ars"
    local out
    if ! CC="$1/$3" ./arsenal build "$program.ars" -o "$program" > "$program.log" 2>&1; then
        echo "$2: did not build: $(cat "$program.log")"
        return
    fi
    if ! out=$($4 timeout 100 "$program" 2>&1 < /dev/null) || grep -qa 'WARNING: ThreadSanitizer' <<< "$out"; then
        # The memory map after a report is long and rarely helps.
        echo "$2: $(grep -aE 'ERROR|WARNING|SUMMARY|runtime error|^ +#[0-5] ' <<< "$out" | head -n 20 || true)"
        echo "  last line: $(tail -n 1 <<< "$out")"
    fi
    rm -f "$program"
}

# Programs that must stop with an Arsenal error, before any sanitizer finds one.
check_stop() {
    ./arsenal check "$2" > /dev/null 2>&1 || return 0
    ./arsenal emit "$2" 2> /dev/null | grep -q '^int main' || return 0
    local program="$1/stop.$(basename "$2" .ars)"
    if ! CC="$1/asan" ./arsenal build "$2" -o "$program" > "$program.log" 2>&1; then return 0; fi
    echo "$2" >> "$1/stopped.txt"
    local out
    out=$(timeout 100 "$program" 2>&1 < /dev/null) || true
    # A clear stop is the runtime's own error, or the error a failing main returned.
    if grep -qaE 'Sanitizer|: runtime error:' <<< "$out" || ! grep -qaE '^(arsenal runtime error|error): ' <<< "$out"; then
        echo "$2: $(head -n 20 <<< "$out")"
    fi
    rm -f "$program"
}
export -f check_compiler check_program check_stop

ls -d tests/*.ars tests/pkg_* | xargs -P "$JOBS" -I{} bash -c 'check_compiler "$0" "$1"' "$work" {} > "$work/compiler.txt"
report "compiler, address and undefined behaviour" "$work/compiler.txt"

# ok_no_main has nothing to run; ok_nested_loops only measures the compiler's speed.
programs=$(ls tests/ok_*.ars | grep -v -e ok_no_main -e ok_nested_loops)
xargs -P "$JOBS" -I{} bash -c 'check_program "$0" "$1" asan ""' "$work" {} <<< "$programs" > "$work/address.txt"
report "$(wc -l <<< "$programs") programs, address, leaks and undefined behaviour" "$work/address.txt"

touch "$work/stopped.txt"
ls tests/err_*.ars | xargs -P "$JOBS" -I{} bash -c 'check_stop "$0" "$1"' "$work" {} > "$work/stops.txt"
report "$(wc -l < "$work/stopped.txt") programs that stop with an error, address and undefined behaviour" "$work/stops.txt"

# ThreadSanitizer stops on some systems unless addresses are fixed.
fixed_addresses=""
if command -v setarch > /dev/null && setarch -R true 2> /dev/null; then fixed_addresses="setarch -R"; fi
programs=$(grep -l spawn $programs)
xargs -P "$JOBS" -I{} bash -c 'check_program "$0" "$1" tsan "$2"' "$work" {} "$fixed_addresses" <<< "$programs" > "$work/thread.txt"
report "$(wc -l <<< "$programs") programs with tasks, threads" "$work/thread.txt"

exit "$FAIL"
