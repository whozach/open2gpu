#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Scan tracked + staged files (and, with --history, every commit and every diff on every
# branch) for personal data, team/tool names or secrets before pushing.
# Usage: scripts/prepush-scan.sh [--history]   (run from anywhere inside the repo)
# Extra private patterns (one per line: LABEL<TAB>REGEX) go in .git/info/scan-blocklist, which is never pushed.
set -u
cd "$(git rev-parse --show-toplevel)" || exit 2
# History scans cover the checked-out branch and origin/main (not unrelated local-only branches).
REFS=HEAD; git rev-parse -q --verify refs/remotes/origin/main >/dev/null && REFS="HEAD refs/remotes/origin/main"
hist=0; [ "${1:-}" = "--history" ] && hist=1
fail=0
SELF=scripts/prepush-scan.sh
BLOCKLIST="$(git rev-parse --git-common-dir)/info/scan-blocklist"
[ -r "$BLOCKLIST" ] || echo "prepush-scan: WARNING no private blocklist at $BLOCKLIST (name checks skipped)"
NOREPLY='[0-9]+\+whozach@users\.noreply\.github\.com'

# check LABEL REGEX  [-i]   reads the text to scan on stdin (lines "path:NN:text" or plain text)
check() {
  local label="$1" rx="$2" icase="${3:-}"
  local hits
  hits=$(grep -InE $icase -e "$rx" 2>/dev/null | head -5)
  if [ -n "$hits" ]; then echo "FOUND $label:"; echo "$hits" | cut -c1-200; return 1; fi
  return 0
}

run_checks() { # reads stdin once into a temp file, runs every pattern on it
  local t; t=$(mktemp); cat > "$t"
  # the noreply author email is the one allowed identity string
  sed -E "s/whozach <$NOREPLY>//g; s/$NOREPLY//g" "$t" > "$t.n"
  local rc=0
  c() { check "$1" "$2" "${3:-}" < "$t.n" || rc=1; }
  c "home path"         '(/home/[a-z_][a-z0-9_-]*/|/Users/[A-Za-z0-9_-]+/|C:\\Users\\)'
  c "email address"     '[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}'
  c "secret/token"      '(ghp_[A-Za-z0-9]{20,}|github_pat_|sk-[A-Za-z0-9]{20,}|AKIA[0-9A-Z]{16}|BEGIN [A-Z ]*PRIVATE KEY|api[_-]?key *[:=] *[A-Za-z0-9]{16,})'
  c "monitor name"      '\bDP-[0-9]+\b'
  c "monitor serial"    '(serial|EDID)[ _-]?(number|no)?[ :=]+[A-Za-z0-9]{6,}' -i
  c "GravityMark result" 'GravityMark[^|]{0,60}(score|[0-9]+(\.[0-9]+)? ?fps)' -i
  c "private IP"        '\b(10\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}|192\.168\.[0-9]{1,3}\.[0-9]{1,3}|172\.(1[6-9]|2[0-9]|3[01])\.[0-9]{1,3}\.[0-9]{1,3})\b'
  # private blocklist (owner/team/platform names etc.): lives in .git/info, never committed or pushed
  if [ -r "$BLOCKLIST" ]; then
    local lbl rx
    while IFS=$'\t' read -r lbl rx; do
      case "$lbl" in ''|\#*) continue;; esac
      c "$lbl" "$rx"
    done < "$BLOCKLIST"
  fi
  # local identity read at runtime, never stored in the repo
  local w
  for w in "$(id -un)" "$(git config user.name 2>/dev/null)" "$(hostname 2>/dev/null)"; do
    [ ${#w} -ge 3 ] && c "local identity '$w'" "\\b$w\\b"
  done
  rm -f "$t" "$t.n"
  return $rc
}

# 1) tracked + staged files
git ls-files -z | grep -zv -x -F "$SELF" | xargs -0 grep -InH -e '' 2>/dev/null | run_checks || fail=1

if [ $hist -eq 1 ]; then
  # 2) every diff on every branch (added and removed lines), minus this script's own patterns
  git log $REFS -p --format='COMMIT %H' -- . ":(exclude)$SELF" | run_checks || fail=1
  # 3) every commit message and identity
  git log $REFS --format='%an <%ae>%n%cn <%ce>%n%B' | run_checks || fail=1
fi

# commit author/committer check (noreply only)
bad=$(git log $REFS --format='%an <%ae>|%cn <%ce>' | sort -u | grep -viE 'noreply\.github\.com')
if [ -n "$bad" ]; then echo "NON-noreply commit identity:"; echo "$bad"; fail=1; fi
[ $fail -eq 0 ] && echo "prepush-scan: clean" || echo "prepush-scan: FIX ABOVE BEFORE PUSH"
exit $fail
