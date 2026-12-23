#!/bin/sh
# Stores every version of every map file in a maps repo's history in a witness's map versions
# (<data dir>/mapversions), so runs played on any of them can be re-simulated.
#
#   tools/mapversions-backfill.sh <maps repo> <witness data dir> [sauer_witness]
#
# Safe to run again: versions already stored are left alone.
set -e
repo=$1
data=$2
witness=${3:-sauer_witness}
[ -d "$repo/.git" ] && [ -d "$data" ] || { echo "usage: $0 <maps repo> <witness data dir> [sauer_witness]" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
start=$(date +%s)
total=$(git -C "$repo" log --format=%H -- '*.ogz' '*.cfg' | wc -l | tr -d ' ')
n=0
git -C "$repo" log --format=%H -- '*.ogz' '*.cfg' | while read -r commit; do
    n=$((n + 1))
    files=0
    stored=0
    git -C "$repo" diff-tree --root --no-commit-id -r --name-only --diff-filter=AM "$commit" -- '*.ogz' '*.cfg' > "$tmp/list"
    while read -r f; do
        out="$tmp/$(basename "$f")"
        git -C "$repo" show "$commit:$f" > "$out"
        if "$witness" -d"$data" -I"$out" | grep -q ": stored as"; then stored=$((stored + 1)); fi
        rm -f "$out"
        files=$((files + 1))
    done < "$tmp/list"
    echo "commit $n/$total $(git -C "$repo" log -1 --format='%h %s' "$commit"): $files files, $stored new versions, $(( $(date +%s) - start ))s elapsed" >&2
done
