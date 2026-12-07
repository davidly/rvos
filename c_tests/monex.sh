#!/bin/bash

for optflag in 0 1 2 3 fast;
do
    mkdir bin"$optflag" 2>/dev/null
    _gnubuild="riscv64-unknown-linux-gnu-c++ $1.c -o bin"$optflag"/$1 -O"$optflag" -mcmodel=medany -mabi=lp64d -march=rv64imadcv -latomic -static -fsigned-char -Wno-format -Wno-format-security"

    # nantst requires NaNs, infinities, and signed zeros at every level.
    if [ "$1" = nantst ] && [ "$optflag" = fast ]; then
        _gnubuild="$_gnubuild -fno-fast-math"
    fi

    if [ "$optflag" != "fast" ]; then
        $_gnubuild &
    else    
        $_gnubuild
    fi
done

echo "Waiting for all processes to complete..."
wait
