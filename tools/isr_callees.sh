#!/bin/sh
# The functions in flash, and the division helpers wherever they are, that the
# timer interrupt can reach, one per line:
#   tools/isr_callees.sh build/firmware-release/rp2040_sequencer.elf
# Compare with test/isr_callees.baseline, made from the RP2040 Release build
# before the timer read its steps directly:
#   tools/isr_callees.sh <elf> | comm -13 test/isr_callees.baseline -
# prints what the timer reaches now and did not then; it should print nothing.
# Follows direct calls, tail calls and the linker's veneers in the disassembly,
# not calls through pointers. The compiler's inlining moves names in and out, so
# compare builds of one compiler. (The baseline: GCC 13.2.1, SDK 2.2.0.)
set -e
OBJDUMP=${OBJDUMP:-arm-none-eabi-objdump}
[ $# = 1 ] || { echo "usage: $0 firmware.elf" >&2; exit 2; }
"$OBJDUMP" -d --no-show-raw-insn "$1" | awk '
    # <name>: starts a function; its address says whether it is in flash.
    /^[0-9a-f]+ <[^>]+>:$/ {
        fn = $2; sub(/^</, "", fn); sub(/>:$/, "", fn)
        flash[fn] = ($1 ~ /^10/)
        next
    }
    # A branch or call to the start of a function (no +offset).
    $2 ~ /^b/ && match($0, /<[^>+]+>/) {
        to = substr($0, RSTART + 1, RLENGTH - 2)
        if (to != fn) calls[fn] = calls[fn] " " to
    }
    END {
        n = 1; queue[1] = "sequencer_timer_isr"; seen[queue[1]] = 1
        if (!(queue[1] in flash)) { print "no sequencer_timer_isr" > "/dev/stderr"; exit 1 }
        for (i = 1; i <= n; i++) {
            f = queue[i]
            if (f ~ /_veneer$/) {           # __name_veneer jumps to name
                t = f; sub(/^__/, "", t); sub(/_veneer$/, "", t)
                calls[f] = calls[f] " " t
            } else if (flash[f] || f ~ /div|mod/) print f
            m = split(calls[f], c, " ")
            for (j = 1; j <= m; j++) if (!(c[j] in seen)) { seen[c[j]] = 1; queue[++n] = c[j] }
        }
    }' | LC_ALL=C sort -u
