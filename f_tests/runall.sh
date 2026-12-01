#!/bin/bash
set -u
script_dir="$(cd -- "$(dirname -- "$0")" && pwd)" || exit 1
cd "$script_dir" || exit 1
runner=(../rvos)
case "${1:-}" in
    "") ;;
    nested) runner=(../rvos -h:200 ../bin/rvos) ;;
    native) runner=() ;;
    rvoscl) runner=(../rvoscl -h:200) ;;
    armos) runner=(../../ArmOS/armos -h:200 ../../ArmOS/bin/rvos -h:100) ;;
    x64os) runner=(../../x64os/x64os -h:200 ../../x64os/bin/rvos -h:100) ;;
    armoscl) runner=(../../ArmOS/armoscl -h:200 ../../ArmOS/bin/rvos -h:100) ;;
    m68) runner=(../../m68/m68 -h:200 ../../m68/rvos/rvos -h:100) ;;
    *) echo "Unknown emulator selection: $1" >&2; exit 2 ;;
esac
outputfile=test_rvos.txt
status=0
date > "$outputfile"
for app in primes sieve e ttt mm unformatted arrays complexmath recursion int64bits characters; do
    echo "$app"
    for opt in 0 1 2 3 fast; do
        echo "test bin$opt/$app" >> "$outputfile"
        "${runner[@]}" "bin$opt/$app.elf" >> "$outputfile" || status=1
    done
done
date >> "$outputfile"
# The first and last lines are timestamps, not regression expectations.
diff -b <(sed '1d;$d' baseline_test_rvos.txt) <(sed '1d;$d' "$outputfile") || status=1
exit "$status"
