#!/usr/bin/env bash
# Usage: tests/run_tests.sh <path-to-vizcomp>
# Compiles the .vc tests to LLVM IR, links them with main.c using clang and runs the result,
# then checks every tests/errors/*.vc file fails with the message on its "// expect:" line.
set -u
VIZCOMP=${1:?usage: run_tests.sh <path-to-vizcomp>}
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$(mktemp -d)
fail=0

for f in "$HERE"/*.vc; do
    name=$(basename "$f" .vc)
    if ! "$VIZCOMP" "$f" -o "$OUT/$name.ll"; then echo "FAIL compile $name"; fail=1; fi
done
if clang -Wno-override-module "$OUT"/*.ll "$HERE/main.c" -lm -o "$OUT/app"; then
    "$OUT/app" || fail=1
else
    echo "FAIL link"; fail=1
fi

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
