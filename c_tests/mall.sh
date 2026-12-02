#!/bin/bash
if [ "$(uname -s)" = Darwin ]; then
    exec bash "$(dirname -- "$0")/mallrv.sh" "$@"
fi
script_dir="$(cd -- "$(dirname -- "$0")" && pwd)" || exit 1
exec "${PYTHON:-python3}" "$script_dir/../tools/build-tests.py" c --bits 64 "$@"
