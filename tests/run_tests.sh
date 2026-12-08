#!/usr/bin/env bash
# Usage: tests/run_tests.sh <path-to-vizcomp>
# 1. Builds tests/*.vc with tests/main.c into one program (vizcomp drives clang) and runs it.
# 2. Builds each tests/run/*.vc into its own program and checks its output and exit code.
# 3. Checks every tests/errors/*.vc fails with the message on its "// expect:" line.
# (--nocrt builds are Windows-only, so run_tests.ps1 covers those.)
set -u
VIZCOMP=${1:?usage: run_tests.sh <path-to-vizcomp>}
HERE=$(cd "$(dirname "$0")" && pwd)
RUNTIME="$HERE/../runtime/vizrt.c"
OUT=$(mktemp -d)
fail=0

if "$VIZCOMP" "$HERE"/*.vc "$HERE/main.c" -lm -o "$OUT/app.exe" --runtime "$RUNTIME"; then
    if appout=$("$OUT/app.exe"); then echo "ok   main.c checks (tests/*.vc linked with C)"
    else echo "FAIL main.c checks"; echo "$appout"; fail=1; fi
else
    echo "FAIL build tests"; fail=1
fi

for f in "$HERE"/run/*.vc; do
    name=$(basename "$f" .vc)
    if ! "$VIZCOMP" "$f" -o "$OUT/run/$name.exe" --runtime "$RUNTIME"; then
        echo "FAIL build run/$name"; fail=1; continue
    fi
    "$OUT/run/$name.exe" > "$OUT/run/$name.out"
    code=$?
    if ! diff -u "$HERE/run/$name.expected" "$OUT/run/$name.out"; then
        echo "FAIL run/$name: output differs"; fail=1
    elif [ $code != 7 ]; then
        echo "FAIL run/$name: exit code $code, expected 7"; fail=1
    else
        echo "ok   run/$name"
    fi
done

for f in "$HERE"/errors/*.vc; do
    name=$(basename "$f" .vc)
    expect=$(head -1 "$f" | sed 's#^// expect: ##')
    if out=$("$VIZCOMP" "$f" -o "$OUT/err.ll" 2>&1); then
        echo "FAIL $name: compiled but should have failed"; fail=1
    elif ! grep -qF -- "$expect" <<<"$out"; then
        echo "FAIL $name: expected '$expect', got:"; echo "$out"; fail=1
    else
        echo "ok   errors/$name"
    fi
done

rm -rf "$OUT"
[ $fail = 0 ] && echo "ALL TESTS PASSED" || echo "SOME TESTS FAILED"
exit $fail
