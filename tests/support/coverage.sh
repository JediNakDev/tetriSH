#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
report_dir="$root/coverage"
profile_pattern="$report_dir/tetrish-%p.profraw"

if command -v llvm-profdata >/dev/null 2>&1; then
    profdata=llvm-profdata
    cov=llvm-cov
elif command -v xcrun >/dev/null 2>&1; then
    profdata="xcrun llvm-profdata"
    cov="xcrun llvm-cov"
else
    echo "coverage: llvm-profdata and llvm-cov are required" >&2
    exit 2
fi

rm -rf "$report_dir"
mkdir -p "$report_dir"
cd "$root"
make clean
coverage_cflags="-Wall -Wextra -Werror=unused-result -O0 -g -Iinclude -Itests/support -fprofile-instr-generate -fcoverage-mapping"
coverage_ldflags="-Llib -fprofile-instr-generate"
if command -v brew >/dev/null 2>&1; then
    openssl_prefix=$(brew --prefix openssl)
    coverage_cflags="$coverage_cflags -I$openssl_prefix/include"
    coverage_ldflags="$coverage_ldflags -L$openssl_prefix/lib"
fi
LLVM_PROFILE_FILE="$profile_pattern" make test-fast \
    CFLAGS="$coverage_cflags" LDFLAGS="$coverage_ldflags"

$profdata merge -sparse "$report_dir"/*.profraw -o "$report_dir/coverage.profdata"
set --
for binary in bin/tests/test_*; do
    [ -f "$binary" ] && [ -x "$binary" ] || continue
    if [ "$#" -eq 0 ]; then
        set -- "$binary"
    else
        set -- "$@" -object "$binary"
    fi
done
$cov report "$@" -instr-profile="$report_dir/coverage.profdata" \
    -show-branch-summary > "$report_dir/summary.txt"
$cov show "$@" -instr-profile="$report_dir/coverage.profdata" \
    -format=html -output-dir="$report_dir/html" -show-branches=count
$cov show "$@" -instr-profile="$report_dir/coverage.profdata" \
    -show-branches=count -show-line-counts-or-regions \
    | awk '/[|] *0[|]/ && /error|fail|timeout|cleanup|return/ { print }' \
    > "$report_dir/uncovered-error-paths.txt"

echo "coverage: $report_dir/summary.txt"
echo "coverage: $report_dir/html/index.html"
echo "coverage: $report_dir/uncovered-error-paths.txt"
