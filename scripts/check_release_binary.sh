#!/bin/sh
set -eu
export LC_ALL=C

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
switches=$(grep -hEo '(mw2_development_env|test_timed)\("((GBL|MW2)_[A-Z0-9_]+)"' \
    "$root"/src/*.[ch] "$root"/tools/glview.c "$root"/tools/gblshell.c \
    "$root"/tools/common3d.h "$root"/tools/gbl/*.[ch] | cut -d '"' -f 2 | sort -u)
test -n "$switches"

for binary do
    contents=$(strings -a "$binary")
    if matches=$(printf '%s\n' "$contents" | grep -Fx "$switches"); then
        printf '%s contains development switches:\n%s\n' "$binary" "$matches" >&2
        exit 1
    fi
    if matches=$(printf '%s\n' "$contents" | grep -E '^(STATE (tick|%s)|SIMHASH |FXTEST |SFXLOG |RADARTHING |walkblk |MW2_(DEBUG|TEST|DBG)(_|$)|\.?z?debug_(info|line|abbrev|str)$|__(asan|ubsan|tsan|msan)_init$)'); then
        printf '%s contains development diagnostics:\n%s\n' "$binary" "$matches" >&2
        exit 1
    fi
    if matches=$(printf '%s\n' "$contents" | grep -E '^\[(WASAPI|WinMM)\]'); then
        printf '%s contains unused miniaudio device diagnostics:\n%s\n' "$binary" "$matches" >&2
        exit 1
    fi
done
