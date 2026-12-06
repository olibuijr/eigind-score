#!/usr/bin/env bash
# Merge the latest upstream MuseScore Studio into Eigind Score.
#
#   tools/sync-upstream.sh            # fetch upstream main, rebrand it, merge it into this branch
#   tools/sync-upstream.sh <commit>   # the same for a commit, tag or branch you name
#
# How it works. Three branches:
#   upstream-main  the last upstream commit that was merged, untouched
#   rebranded      that same tree after tools/rebrand.py, nothing else
#   main           rebranded plus the hand-made Eigind changes
# Each run rebrands the new upstream tree, commits it on "rebranded" and merges that into the
# current branch. Git then only sees what upstream really changed, so conflicts arise only where
# upstream touched a line that Eigind edited by hand. Nothing is built or pushed.
#
# Settings: UPSTREAM_REMOTE (default "upstream"), UPSTREAM_BRANCH (default "main").
# Read docs/upstream.md before the first run.
set -euo pipefail

cd "$(git -C "$(dirname "${BASH_SOURCE[0]}")" rev-parse --show-toplevel)"
REMOTE="${UPSTREAM_REMOTE:-upstream}"
BRANCH="${UPSTREAM_BRANCH:-main}"
die() { echo "sync-upstream: $*" >&2; exit 1; }

[ -z "$(git status --porcelain --untracked-files=no)" ] || die "commit or stash your changes first"
if git rev-parse -q --verify MERGE_HEAD >/dev/null; then
  die "a merge is in progress: finish it (git commit) or drop it (git merge --abort)"
fi

if [ $# -ge 1 ]; then
  new="$(git rev-parse --verify "$1^{commit}")" || die "no such commit: $1"
else
  echo "Fetching $REMOTE $BRANCH ..."
  git fetch --no-tags "$REMOTE" "$BRANCH"
  new="$(git rev-parse FETCH_HEAD)"
fi
short="$(git rev-parse --short "$new")"
old="$(git rev-parse -q --verify refs/heads/upstream-main || true)"
prev="$(git rev-parse -q --verify refs/heads/rebranded || true)"

if [ -n "$prev" ] && [ "$new" = "$old" ] && git merge-base --is-ancestor "$prev" HEAD; then
  echo "Already up to date with upstream $short."
  exit 0
fi
if [ -n "$old" ] && [ "$new" != "$old" ]; then
  git merge-base --is-ancestor "$old" "$new" || die "upstream $short does not contain the last merged commit $(git rev-parse --short "$old") (was upstream rewritten?)"
  echo "Upstream moved $(git rev-parse --short "$old") -> $short: $(git rev-list --count "$old..$new") commit(s)."
fi

# Rebrand the new upstream tree in a throwaway worktree.
tmp="$(mktemp -d)"
cleanup() { git worktree remove --force "$tmp/tree" >/dev/null 2>&1 || true; rm -rf "$tmp"; }
trap cleanup EXIT
git worktree add --quiet --detach "$tmp/tree" "$new"
python3 tools/rebrand.py --root "$tmp/tree"
git -C "$tmp/tree" add -A
tree="$(git -C "$tmp/tree" write-tree)"
parents=(-p "$new")
if [ -n "$prev" ]; then parents=(-p "$prev" -p "$new"); fi
commit="$(git commit-tree "$tree" "${parents[@]}" -m "Rebrand of upstream MuseScore Studio $short

The tree of musescore/MuseScore@$new after tools/rebrand.py, with no other change.")"
cleanup
trap - EXIT

git update-ref refs/heads/rebranded "$commit"
git update-ref refs/heads/upstream-main "$new"

echo "Merging into $(git rev-parse --abbrev-ref HEAD) ..."
if ! git merge --no-ff --no-edit -m "Merge upstream MuseScore Studio $short" rebranded; then
  echo
  echo "Conflicts (upstream changed lines Eigind edited by hand):"
  git diff --name-only --diff-filter=U | sed 's/^/  /'
  echo "Resolve them, then: git add <files> && git commit"
  exit 1
fi

# Brand text the mechanical rebrand does not decide. A person looks at each line printed here.
# Paths listed in tools/brand-allow.txt are left out.
allow=()
while IFS= read -r line; do
  line="$(printf '%s' "$line" | sed -e 's/#.*//' -e 's/[[:space:]]*$//')"
  [ -n "$line" ] && allow+=(":(exclude)$line")
done < tools/brand-allow.txt
left="$(git grep -n -I -i -E 'musescore studio|musescore\.(org|com)' -- . ${allow[@]+"${allow[@]}"} | cut -c1-200 || true)"
if [ -n "$left" ]; then
  echo
  echo "Upstream brand text to review (edit it, or list the path in tools/brand-allow.txt):"
  echo "$left"
fi

echo
echo "Merged upstream $short. Next: check the build (see docs/upstream.md), then update CHANGELOG.md."
