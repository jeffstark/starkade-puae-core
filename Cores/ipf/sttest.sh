#!/bin/bash
# Runs sttest over every .ipf in the given folders (searched to any depth), unpacking .zip files to a scratch folder
# first. It compiles Hatari's own IPF reader from src/hatari, so fetch and patch that tree first (build-cores.sh).
# Usage: ./sttest.sh /tmp/some-copy-of-disks ...   (work on copies: never point it at the library itself)
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
H="$HERE/../src/hatari/src"
WORK="$(mktemp -d /tmp/sttest.XXXXXX)"; trap 'rm -rf "$WORK"' EXIT
: > "$WORK/config.h"   # Hatari's headers include the build's config.h; nothing in it matters here
cc -O2 -w -I"$WORK" -I"$H" -I"$H/includes" -I"$H/debug" -I"$HERE" -o "$WORK/sttest" "$HERE/sttest.c" "$HERE/ipf_caps.c" || exit 1
status=0
while IFS= read -r -d '' f; do
  case "$f" in
    *.zip) rm -rf "$WORK/x"; mkdir "$WORK/x"; unzip -qq -j -o "$f" '*.ipf' -d "$WORK/x" 2>/dev/null
           ls "$WORK/x"/*.ipf >/dev/null 2>&1 || { echo "skip $(basename "$f"): no .ipf inside"; continue; }
           "$WORK/sttest" "$WORK/x"/*.ipf || status=1 ;;
    *)     "$WORK/sttest" "$f" || status=1 ;;
  esac
done < <(find "$@" \( -name '*.zip' -o -name '*.ipf' \) -print0 | sort -z)
exit $status
