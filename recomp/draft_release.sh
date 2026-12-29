#!/bin/bash
# Make the draft Release on GitHub (.github/workflows/installer.yml, "Run workflow"). A draft is
# only visible to the repository's owner until it is published by hand; its tag is made then.
#   recomp/draft_release.sh check VERSION          may this version be released from here?
#   recomp/draft_release.sh make  VERSION FILES..  make the draft, or put new files in it
# Needs gh, GH_TOKEN, GITHUB_REPOSITORY, GITHUB_REF and GITHUB_SHA.
set -e
MODE="$1"; V="$2"; shift 2
fail() { echo "::error::$1"; exit 1; }
CODE=$(sed -n 's/^#define AppVersion "\(.*\)"\r*$/\1/p' "$(dirname "$0")/installer/topgun_rc.iss")
[ "$V" = "$CODE" ] || fail "You asked for version $V, but AppVersion in recomp/installer/topgun_rc.iss is $CODE. Change one of them."
[ "$GITHUB_REF" = refs/heads/main ] || fail "Releases are made from main, not from $GITHUB_REF."
# all Releases, drafts too where the token may see them: "tag draft"
RELEASES=$(gh api "repos/$GITHUB_REPOSITORY/releases?per_page=100" --jq '.[] | "\(.tag_name) \(.draft)"')
STATE=$(awk -v v="$V" '$1 == v { print $2 }' <<< "$RELEASES")
grep -q false <<< "$STATE" && fail "Release $V is already published. Raise AppVersion in recomp/installer/topgun_rc.iss first."
TAGS=$(gh api "repos/$GITHUB_REPOSITORY/git/matching-refs/tags/$V" --jq '.[].ref')
grep -qxF "refs/tags/$V" <<< "$TAGS" && fail "Tag $V already exists. Delete it, or raise AppVersion in recomp/installer/topgun_rc.iss."
[ "$MODE" = make ] || { echo "Version $V can be released."; exit 0; }
if [ -n "$STATE" ]; then
    echo "Draft $V exists: replacing its files and keeping its text."
    gh release upload "$V" --repo "$GITHUB_REPOSITORY" --clobber "$@"
    gh release edit "$V" --repo "$GITHUB_REPOSITORY" --draft --target "$GITHUB_SHA"
else
    gh release create "$V" --repo "$GITHUB_REPOSITORY" --draft --target "$GITHUB_SHA" --title "$V" --notes-file - "$@" <<EOF
Unofficial Windows 10/11 version of *Top Gun: Fire at Will!* (1996).

**You need your own CDs of the game**, or images of them. No game files are included.

1. Download \`TopGunFireAtWill-Recompiled-Setup-$V.exe\` below and run it.
2. Choose CD 1 and CD 2 when setup asks. It copies the game and prepares it for your PC, which takes a few minutes.

\`compiler-sources-$V.zip\` is the source code of the bundled compilers. You don't need it to play.
EOF
fi
