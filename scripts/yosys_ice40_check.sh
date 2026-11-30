#!/bin/sh
set -eu

yosys_bin=${YOSYS:-yosys}
if ! command -v "$yosys_bin" >/dev/null 2>&1; then
    printf 'ERROR: Yosys executable not found: %s\n' "$yosys_bin" >&2
    exit 127
fi

rtl_files="rtl/record_comparator.sv rtl/record_bank.sv rtl/search_dispatcher.sv rtl/multi_lane_engine.sv"
log_file=$(mktemp)
trap 'rm -f "$log_file"' 0
trap 'exit 1' HUP INT TERM

printf 'Yosys iCE40 technology mapping: '
"$yosys_bin" -V

for lanes in 8 16; do
    printf '\n=== NUM_LANES=%s, MEM_DEPTH=50000 ===\n' "$lanes"
    yosys_script="read_verilog -sv -defer $rtl_files; chparam -set NUM_LANES $lanes -set MEM_DEPTH 50000 multi_lane_engine; synth_ice40 -top multi_lane_engine"
    if ! "$yosys_bin" -Q -p "$yosys_script" >"$log_file" 2>&1; then
        cat "$log_file" >&2
        exit 1
    fi

    awk '
        /^=== multi_lane_engine ===$/ {
            capturing = 1
            current = $0 ORS
            next
        }
        capturing {
            current = current $0 ORS
            if (/^Warnings:/) {
                last = current
                capturing = 0
            }
        }
        END {
            if (last == "") {
                print "ERROR: Yosys output did not contain the final stat summary." > "/dev/stderr"
                exit 1
            }
            printf "%s", last
        }
    ' "$log_file"

    printf 'Non-fatal Yosys warnings:\n'
    warning_lines=$(awk '
        /^(Warning:|ABC: Warning:|Warnings:)/ && !seen[$0]++ { print }
    ' "$log_file")
    if [ -n "$warning_lines" ]; then
        printf '%s\n' "$warning_lines"
    else
        printf 'none\n'
    fi
done
