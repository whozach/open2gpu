#!/usr/bin/env bash
# Scan tracked + staged files for personal data or secrets before pushing.
# Usage: scripts/prepush-scan.sh   (run from anywhere inside the repo)
set -u
cd "$(git rev-parse --show-toplevel)" || exit 2
fail=0
files=$(git ls-files)
check() { # label, regex
  hits=$(echo "$files" | xargs -d '\n' grep -InEH -e "$2" -- 2>/dev/null | grep -v 'scripts/prepush-scan.sh' | head -5)
  if [ -n "$hits" ]; then echo "FOUND $1:"; echo "$hits"; fail=1; fi
}
check "home path"        '(/home/[a-z_][a-z0-9_-]*/|/Users/[A-Za-z0-9_-]+/|C:\\Users\\)'
check "email address"    '[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}'
check "secret/token"     '(ghp_[A-Za-z0-9]{20,}|github_pat_|sk-[A-Za-z0-9]{20,}|AKIA[0-9A-Z]{16}|BEGIN [A-Z ]*PRIVATE KEY|api[_-]?key *[:=] *[A-Za-z0-9]{16,})'
# local user / real name from this machine (read at runtime, never stored in the repo)
for w in "$(id -un)" "$(git config user.name 2>/dev/null)" "$(hostname 2>/dev/null)"; do
  [ ${#w} -ge 3 ] && check "local identity '$w'" "\\b$w\\b"
done
# commit author/committer check
bad=$(git log --format='%an <%ae>|%cn <%ce>' | sort -u | grep -viE 'noreply\.github\.com' )
if [ -n "$bad" ]; then echo "NON-noreply commit identity:"; echo "$bad"; fail=1; fi
[ $fail -eq 0 ] && echo "prepush-scan: clean" || echo "prepush-scan: FIX ABOVE BEFORE PUSH"
exit $fail
