#!/bin/bash
# Runs ipftest over every .ipf in the given folders, unpacking .zip files to a scratch folder first.
# Usage: ./ipftest.sh /tmp/some-copy-of-disks ...   (work on copies: never point it at the library itself)
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="$(mktemp -d /tmp/ipftest.XXXXXX)"; trap 'rm -rf "$WORK"' EXIT
cc -O2 -Wall -o "$WORK/ipftest" "$HERE/ipftest.c" "$HERE/ipf_caps.c" || exit 1
status=0
for dir in "$@"; do
  for f in "$dir"/*.zip "$dir"/*.ipf; do
    [ -f "$f" ] || continue
    case "$f" in
      *.zip) rm -rf "$WORK/x"; mkdir "$WORK/x"; unzip -qq -j -o "$f" '*.ipf' -d "$WORK/x" 2>/dev/null
             ls "$WORK/x"/*.ipf >/dev/null 2>&1 || { echo "skip $(basename "$f"): no .ipf inside"; continue; }
             "$WORK/ipftest" "$WORK/x"/*.ipf || status=1 ;;
      *)     "$WORK/ipftest" "$f" || status=1 ;;
    esac
  done
done
exit $status
