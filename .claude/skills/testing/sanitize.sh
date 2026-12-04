#!/bin/sh
# Run the shell's installed automation tests under ASan, UBSan and LSan.
#   sanitize.sh [module ...]     (default: every module listed in
#   shell/tests/shell/automation-modules, with the shell options it gives each)
# Builds .#nitronic-shell-sanitized from this checkout, runs each module with
# run-module.sh, and prints one line per module; reports and logs land in
# $OUT (default: a fresh temp dir, printed at the end). LEAKS=0 skips leak checks.
# FLAKE builds another tree (git+file://<repo>?rev=<sha>, to keep others' edits out).
# Exits nonzero when any module logged a problem or a sanitizer reported.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd); REPO=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/nitronic-sanitize.XXXX")}; mkdir -p "$OUT"
FLAKE=${FLAKE:-$REPO}
PATHS=$(nix build --no-link --print-out-paths "$FLAKE#nitronic-shell-sanitized^out,tests" 2>"$OUT/build.log") \
  || { echo "build failed: $OUT/build.log"; exit 1; }
SH=$(echo "$PATHS" | grep -v -- '-tests$'); TESTS=$(echo "$PATHS" | grep -- '-tests$')/lib/nitronic-shell/tests
export MESA=${MESA:-$(nix build --no-link --print-out-paths --inputs-from "$FLAKE" nixpkgs#mesa | head -1)}
export GDB=0 TMO=${TMO:-240} PASS="ASAN_OPTIONS UBSAN_OPTIONS LSAN_OPTIONS"
# The automation modules alone: the waste modules and their preload are a separate check
MODS=${*:-$(grep -v '^#' "$TESTS/automation-modules" | cut -d' ' -f1)}
bad=0
for m in $MODS; do
  export ASAN_OPTIONS="detect_leaks=${LEAKS:-1}:verify_asan_link_order=0:halt_on_error=0:log_path=$OUT/asan-$m"
  export LSAN_OPTIONS="suppressions=$REPO/shell/tests/sanitizers/lsan.supp:print_suppressions=0"
  export UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=0:log_path=$OUT/ubsan-$m"
  OPTS=$(grep "^$m " "$TESTS/automation-modules" | cut -d' ' -f2- || true)
  R=$("$HERE/run-module.sh" "$SH" "$TESTS/$m.so" -- $OPTS); cp "$R/log" "$OUT/log-$m"; rm -rf "$R"
  reports=$(cat "$OUT"/asan-$m.* "$OUT"/ubsan-$m.* 2>/dev/null | grep -cE '^==[0-9]+==ERROR|runtime error' || true)
  problems=$(grep -cE 'CRITICAL|Clutter-WARNING|GLib-GObject-WARNING|exit status|runtime error|AddressSanitizer' "$OUT/log-$m" || true)
  echo "$m: $problems problems in the log, $reports sanitizer reports"
  [ "$problems$reports" = 00 ] || bad=1
done
echo "reports and logs: $OUT"
exit $bad
