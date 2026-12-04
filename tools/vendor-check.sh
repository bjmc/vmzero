#!/bin/sh
# Report how far the vendored files have drifted from upstream PSP2DC.
#
#   tools/vendor-check.sh          report
#   tools/vendor-check.sh --fail   exit 1 on any change (pre-commit / CI)
#
# cardfs.c/.h are expected to be byte-identical: if they change, upstream moved
# and we should adopt the new version. vmu_core.* are expected to differ (see the
# headers), so a change there means upstream moved under our patches and the
# three documented deviations need re-checking.
set -e
cd "$(dirname "$0")/.."

UPSTREAM=${UPSTREAM:-scratch/upstream}
[ -d "$UPSTREAM/psp/app" ] || { echo "run 'just upstream' first" >&2; exit 1; }

FAIL=0
printf '%-12s %-10s %s\n' FILE STATE DETAIL
for f in cardfs.c cardfs.h vmu_core.c vmu_core.h; do
    if diff -q "src/$f" "$UPSTREAM/psp/app/$f" >/dev/null 2>&1; then
        printf '%-12s %-10s %s\n' "$f" identical ""
    else
        n=$(diff "src/$f" "$UPSTREAM/psp/app/$f" | grep -cE '^[<>]' || true)
        printf '%-12s %-10s %s\n' "$f" modified "$n diff lines vs upstream"
        # cardfs is meant to be untouched, so any diff there is drift.
        case "$f" in cardfs.*) FAIL=1 ;; esac
    fi
done

echo
echo "upstream HEAD: $(cd "$UPSTREAM" && git rev-parse --short HEAD 2>/dev/null || echo unknown)"
echo "expected patches in vmu_core.*: trimmed flash (accessors + sized alloc),"
echo "game_blocks() on a short image, vmu_core_halted/flash_mut/flash_len, flash_dirty."

if [ "${1:-}" = "--fail" ] && [ "$FAIL" -ne 0 ]; then
    echo
    echo "cardfs.* differs from upstream but is meant to be verbatim." >&2
    exit 1
fi
