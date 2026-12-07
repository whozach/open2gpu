#!/usr/bin/env bash
# Open2GPU: export a fork branch's own commits as a patch series (hosting option B: patches
# only, no fork repository). Read-only on the fork; writes only into the output folder.
#
#   scripts/export-fork-patches.sh --repo DIR --base COMMIT --out DIR [--head REF]
#       [--upstream URL] [--license TEXT] [--blocklist FILE] [--no-verify]
#
#   --repo      the fork checkout (any folder inside it)
#   --base      the upstream commit the branch starts from (every commit after it is ours)
#   --head      the branch tip to export (default HEAD)
#   --out       output folder; must not exist yet, or be empty
#   --upstream  upstream repository URL, written to README.txt (optional)
#   --license   licence of the patches, written to README.txt, e.g. "LGPL-2.1-or-later" (optional)
#   --blocklist private patterns, one per line "LABEL<TAB>REGEX" (default: this repo's
#               .git/info/scan-blocklist when readable); a hit in any patch refuses the export
#   --no-verify skip the apply check
#
# Refuses (exit 1, nothing left in the output folder) when:
#   - base is not an ancestor of head, or base..head is empty;
#   - base..head holds a merge commit (the series must apply as a straight line);
#   - an author or committer of base..head is not a GitHub noreply address (so upstream
#     history and other people's commits are never exported, and no private address is);
#   - a patch header or an added line holds a home path, an e-mail address other than a GitHub
#     noreply address, or a blocklist pattern (context lines are upstream's own text);
#   - the apply check fails: a temporary clone at base, "git am" of the series, and the
#     resulting tree must equal head's tree exactly.
#
# Output: NNNN-*.patch (git format-patch, no signature, full index lines), series (file names
# in order), BASE (base and head commits, commit count), README.txt (what the series is and how
# to apply it), SHA256SUMS (of all the above). Exit 0 ok, 1 refused, 2 usage.
# SPDX-License-Identifier: MIT
set -u

REPO="" BASE="" HEAD_REF=HEAD OUT="" UPSTREAM="" LICENSE_TEXT="" BLOCKLIST="" VERIFY=1
usage() { sed -n '4,15p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
while [ $# -gt 0 ]; do
  case $1 in
    --repo) REPO=${2:-}; shift 2 ;;
    --base) BASE=${2:-}; shift 2 ;;
    --head) HEAD_REF=${2:-}; shift 2 ;;
    --out) OUT=${2:-}; shift 2 ;;
    --upstream) UPSTREAM=${2:-}; shift 2 ;;
    --license) LICENSE_TEXT=${2:-}; shift 2 ;;
    --blocklist) BLOCKLIST=${2:-}; shift 2 ;;
    --no-verify) VERIFY=0; shift ;;
    -h|--help) usage ;;
    *) echo "export-fork-patches: unknown option $1"; usage ;;
  esac
done
[ -n "$REPO" ] && [ -n "$BASE" ] && [ -n "$OUT" ] || usage

refuse() { echo "export-fork-patches: REFUSED: $*"; [ -n "${CREATED:-}" ] && rm -rf "$OUT"; exit 1; }

REPO=$(git -C "$REPO" rev-parse --show-toplevel 2>/dev/null) || { echo "export-fork-patches: $REPO is not a git checkout"; exit 2; }
base=$(git -C "$REPO" rev-parse -q --verify "$BASE^{commit}") || { echo "export-fork-patches: unknown base $BASE"; exit 2; }
head=$(git -C "$REPO" rev-parse -q --verify "$HEAD_REF^{commit}") || { echo "export-fork-patches: unknown head $HEAD_REF"; exit 2; }
if [ -z "$BLOCKLIST" ]; then
  own=$(git -C "$(dirname "$0")" rev-parse --path-format=absolute --git-common-dir 2>/dev/null)/info/scan-blocklist
  [ -r "$own" ] && BLOCKLIST=$own
fi
[ -z "$BLOCKLIST" ] || [ -r "$BLOCKLIST" ] || { echo "export-fork-patches: cannot read blocklist $BLOCKLIST"; exit 2; }

# ---- checks on the commits (before anything is written)
git -C "$REPO" merge-base --is-ancestor "$base" "$head" || refuse "base $base is not an ancestor of $head"
count=$(git -C "$REPO" rev-list --count "$base..$head")
[ "$count" -gt 0 ] || refuse "no commits between base and head"
merges=$(git -C "$REPO" rev-list --merges "$base..$head" | head -3)
[ -z "$merges" ] || refuse "merge commits in the range: $(echo $merges)"
NOREPLY='^[0-9]+\+[A-Za-z0-9-]+@users\.noreply\.github\.com$'
bad=$(git -C "$REPO" log --format='%h %ae%n%h %ce' "$base..$head" | sort -u | while read -r h e; do
  [[ $e =~ $NOREPLY ]] || echo "$h"; done | sort -u | head -5)
[ -z "$bad" ] || refuse "commits not by a GitHub noreply identity: $(echo $bad)"

# ---- write
if [ -e "$OUT" ]; then
  [ -d "$OUT" ] && [ -z "$(ls -A "$OUT")" ] || { echo "export-fork-patches: $OUT exists and is not an empty folder"; exit 2; }
else
  mkdir -p "$OUT" || exit 2
  CREATED=1
fi
OUT=$(cd "$OUT" && pwd)
# an empty folder that existed before is emptied again on refusal
[ -z "${CREATED:-}" ] && trap '[ "${ok:-0}" = 1 ] || find "$OUT" -mindepth 1 -delete' EXIT

git -C "$REPO" -c core.abbrev=12 -c diff.noprefix=false format-patch -q --no-signature --full-index \
  --no-numbered --zero-commit -o "$OUT" "$base..$head" || refuse "git format-patch failed"
(cd "$OUT" && ls -1 [0-9][0-9][0-9][0-9]-*.patch) > "$OUT/series"
[ "$(wc -l < "$OUT/series")" -eq "$count" ] || refuse "expected $count patches, got $(wc -l < "$OUT/series")"

# ---- content checks on what we add: each patch's header and its added lines (context and
# removed lines are upstream's own, already public text)
added=$(cd "$OUT" && awk '
  FNR == 1 { body = 0 }
  /^diff --git / { body = 1 }
  (!body || (/^\+/ && !/^\+\+\+ /)) { print FILENAME ":" FNR ":" $0 }' $(cat series))
hits=$(printf '%s\n' "$added" | grep -E '/home/[A-Za-z0-9._-]+/|/Users/[A-Za-z0-9._-]+/' | head -3)
[ -z "$hits" ] && hits=$(printf '%s\n' "$added" | grep -oE '^[^:]+:[0-9]+:|[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}' \
  | awk '/:[0-9]+:$/ { at = $0; next } { print at $0 }' | grep -vE ':[0-9]+\+[A-Za-z0-9-]+@users\.noreply\.github\.com$' | head -3)
if [ -z "$hits" ] && [ -n "$BLOCKLIST" ]; then
  # the noreply identity (a name followed by its users.noreply.github.com address) is the one allowed
  # identity string, as in prepush-scan.sh
  added=$(printf '%s\n' "$added" | sed -E 's/[A-Za-z0-9._-]+ <[0-9]+\+[A-Za-z0-9-]+@users\.noreply\.github\.com>//g;
    s/[0-9]+\+[A-Za-z0-9-]+@users\.noreply\.github\.com//g')
  while IFS=$'\t' read -r label rx; do
    [ -z "$label" ] || [ "${label#\#}" != "$label" ] || [ -z "$rx" ] && continue
    h=$(printf '%s\n' "$added" | grep -E -e "$rx" | head -1 | cut -d: -f1,2)   # case as in prepush-scan.sh
    [ -n "$h" ] && { hits="blocklist $label at $h"; break; }
  done < "$BLOCKLIST"
fi
[ -z "$hits" ] || refuse "private data in the patches: $(echo "$hits" | cut -c1-160 | tr '\n' ' ')"

# ---- apply check: base + series must give head's tree exactly
if [ "$VERIFY" = 1 ]; then
  tmp=$(mktemp -d "${TMPDIR:-/tmp}/o2g-patch-check.XXXXXX")
  if ! git clone -q --no-checkout --shared "$REPO" "$tmp/c" 2>"$tmp/clone.log" \
      || ! git -C "$tmp/c" -c advice.detachedHead=false checkout -q "$base" 2>>"$tmp/clone.log"; then
    rm -rf "$tmp"; refuse "temporary clone at base failed"
  fi
  if ! (cd "$OUT" && git -C "$tmp/c" -c user.name=patch-check -c user.email=patch-check@invalid \
        am -q --keep-cr $(sed "s|^|$OUT/|" series)) >"$tmp/am.log" 2>&1; then
    tail -5 "$tmp/am.log"; rm -rf "$tmp"; refuse "the series does not apply to base"
  fi
  got=$(git -C "$tmp/c" rev-parse HEAD^{tree}); want=$(git -C "$REPO" rev-parse "$head^{tree}")
  rm -rf "$tmp"
  [ "$got" = "$want" ] || refuse "base + series gives tree $got, head has $want"
fi

# ---- metadata
{
  echo "base $base"
  echo "head $head"
  echo "commits $count"
} > "$OUT/BASE"
{
  echo "Open2GPU patch series: $count patches."
  echo
  echo "They apply on top of upstream commit $base${UPSTREAM:+ of $UPSTREAM}."
  [ -n "$LICENSE_TEXT" ] && echo "Licence of the patches: $LICENSE_TEXT (the licence of the files they change)."
  echo
  echo "Apply in a clean checkout of that commit:"
  echo "    git am --keep-cr \$(sed 's|^|PATH/TO/THIS/FOLDER/|' PATH/TO/THIS/FOLDER/series)"
  echo "Check the files first: sha256sum -c SHA256SUMS (in this folder)."
} > "$OUT/README.txt"
(cd "$OUT" && sha256sum $(cat series) series BASE README.txt > SHA256SUMS)
ok=1
echo "export-fork-patches: $count patches written to $OUT$([ "$VERIFY" = 1 ] && echo ", apply check passed (tree $want)")"
