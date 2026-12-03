#!/bin/sh
# Run the shell's installed automation tests under ASan, UBSan and LSan.
#   sanitize.sh [module ...]     (default: every module in the build)
# Builds .#nitronic-shell-sanitized from this checkout, runs each module with
# run-module.sh, and prints one line per module; reports and logs land in
# $OUT (default: a fresh temp dir, printed at the end). LEAKS=0 skips leak checks.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd); REPO=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/nitronic-sanitize.XXXX")}; mkdir -p "$OUT"
SH=$(nix build --no-link --print-out-paths "$REPO#nitronic-shell-sanitized" 2>"$OUT/build.log") \
  || { echo "build failed: $OUT/build.log"; exit 1; }
export MESA=${MESA:-$(nix build --no-link --print-out-paths --inputs-from "$REPO" nixpkgs#mesa | head -1)}
export GDB=0 TMO=${TMO:-240} PASS="ASAN_OPTIONS UBSAN_OPTIONS LSAN_OPTIONS"
MODS=${*:-$(cd "$SH/lib/nitronic-shell/tests" && ls *.so | sed 's/\.so$//')}
for m in $MODS; do
  export ASAN_OPTIONS="detect_leaks=${LEAKS:-1}:verify_asan_link_order=0:halt_on_error=0:log_path=$OUT/asan-$m"
  export LSAN_OPTIONS="suppressions=$REPO/shell/tests/sanitizers/lsan.supp:print_suppressions=0"
  export UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=0:log_path=$OUT/ubsan-$m"
  R=$("$HERE/run-module.sh" "$SH" "$SH/lib/nitronic-shell/tests/$m.so"); cp "$R/log" "$OUT/log-$m"; rm -rf "$R"
  reports=$(cat "$OUT"/asan-$m.* "$OUT"/ubsan-$m.* 2>/dev/null | grep -cE '^==[0-9]+==ERROR|runtime error' || true)
  echo "$m: $(grep -cE 'CRITICAL|exit status|runtime error|AddressSanitizer' "$OUT/log-$m" || true) problems in the log, $reports sanitizer reports"
done
echo "reports and logs: $OUT"
