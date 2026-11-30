#!/usr/bin/env bash
# Runs the whole test suite and prints a gcov-based coverage report for src/.
#
#   scripts/coverage.sh [build-dir] [source-dir]
#
# The build directory must have been configured with -DENABLE_COVERAGE=ON.
# Output:  <build-dir>/coverage/*.gcov   annotated sources produced by gcov
#          <build-dir>/coverage/summary.txt
#          <build-dir>/coverage/html/index.html   (only when lcov + genhtml are installed)
set -euo pipefail

BUILD=$(realpath "${1:-build}")
SRC=$(realpath "${2:-$(dirname "$0")/..}")
OUT="$BUILD/coverage"

command -v gcov >/dev/null || { echo "gcov not found (apt install gcc)"; exit 1; }
[ -x "$BUILD/isbn2bibtex_tests" ] || { echo "$BUILD/isbn2bibtex_tests not built"; exit 1; }

# Stale .gcda files from an older build give "different checksum" errors and wrong numbers.
find "$BUILD" -name '*.gcda' -delete
rm -rf "$OUT" && mkdir -p "$OUT"

echo "== running tests =="
# A failing test must not prevent the coverage report: remember the status and report it at the end.
TEST_STATUS=0
( cd "$BUILD" && ctest --output-on-failure -j"$(nproc)" ) || TEST_STATUS=$?
[ "$TEST_STATUS" -eq 0 ] || echo "WARNING: some tests failed (ctest exit code $TEST_STATUS); coverage is still generated."

echo "== gcov =="
# One gcov run per instrumented object file of the program (library + main), with branch probabilities.
: > "$OUT/gcov.log"
while IFS= read -r gcno; do
  ( cd "$OUT" && gcov --branch-probabilities --branch-counts --demangled-names \
        --object-directory "$(dirname "$gcno")" "$gcno" >> gcov.log 2>&1 || true )
done < <(find "$BUILD/CMakeFiles/isbn2bibtex_lib.dir" "$BUILD/CMakeFiles/isbn2bibtex.dir" -name '*.gcno')

# Summary for the program sources only (not tests, not system headers).
{
  echo "File                              Lines     Branches (taken at least once)"
  for f in isbn2bibtex.cpp main.cpp; do
    awk -v file="$f" '
      /^File / { cur = ($0 ~ "src/" file "\x27$") }
      cur && /^Lines executed:/ { l = $0 }
      cur && /^Branches executed:/ { b = $0 }
      cur && /^Taken at least once:/ { t = $0 }
      END { if (l != "") printf "%-33s %s | %s | %s\n", file, l, b, t }' "$OUT/gcov.log"
  done
} | tee "$OUT/summary.txt"

echo
echo "Uncovered lines (gcov marker #####) in src/:"
grep -nE '^ +#####:' "$OUT"/isbn2bibtex.cpp.gcov "$OUT"/main.cpp.gcov 2>/dev/null | sed 's/^/  /' || echo "  none"

if command -v lcov >/dev/null && command -v genhtml >/dev/null; then
  lcov --quiet --capture --directory "$BUILD" --base-directory "$SRC" --output-file "$OUT/all.info" \
       --rc branch_coverage=1 --ignore-errors mismatch,inconsistent,unused,negative,gcov 2>/dev/null || true
  lcov --quiet --extract "$OUT/all.info" "$SRC/src/*" --output-file "$OUT/src.info" --rc branch_coverage=1 \
       --ignore-errors unused,inconsistent 2>/dev/null || true
  genhtml --quiet "$OUT/src.info" --output-directory "$OUT/html" --branch-coverage \
       --ignore-errors inconsistent,corrupt,unmapped,category 2>/dev/null || true
  echo; echo "HTML report: $OUT/html/index.html"
fi

exit "$TEST_STATUS"
