# Eigind Score: how the fork works

Eigind Score is a fork of MuseScore Studio (https://github.com/musescore/MuseScore, GPL-3.0-only).
Upstream is the `upstream` remote, which is fetch-only: this repository never pushes to it.
The modified program is published as its own project; see NOTICE-EIGIND.md.

## Branches

- `upstream-main`: the last upstream commit we merged, untouched.
- `rebranded`: that same tree after `tools/rebrand.py`, nothing else. It is a commit of its own,
  so each sync is a reviewable diff of the branding alone.
- `main`: the rebranded tree plus our hand-made changes. This is what we build and ship.

## Syncing with upstream

    tools/sync-upstream.sh            # fetch upstream main and merge it
    tools/sync-upstream.sh <commit>   # the same for a tag, branch or commit

The script rebrands the new upstream tree in a throwaway worktree, commits it on `rebranded`
and merges `rebranded` into the current branch. Git then only sees what upstream really changed.
Conflicts appear only where upstream touched a line we edited by hand. The script prints the
upstream brand text that is left (`MuseScore Studio`, `musescore.org`, `musescore.com`); edit
those lines, or list a path in `tools/brand-allow.txt` when the text must stay.

After a sync, check the build and the rebrand (commands below) and update CHANGELOG.md.

## What the rebrand changes and keeps

`tools/rebrand.py` documents every rule in its docstring. In short:

- Changed: the product name and identifiers (version.cmake, the program file `eigind-score` on
  Linux and BSD, `EigindScore` on Windows and macOS), the settings organisation (Eigind), the
  Linux desktop, AppStream and MIME files (id `is.olibuijr.eigind.score`), the user-visible
  "MuseScore Studio" text in string literals and in the translation catalogs, the help and issue
  links (https://apps.olibuijr.com/score), the update check and crash uploads (off by default in SetupConfigure.cmake;
  the cloud modules stay as upstream ships them, so musescore.com and audio.com cloud features remain available),
  and upstream's CI workflows (removed).
- Kept on purpose: copyright and licence headers, file formats and extensions (.mscz, .mscx,
  "MuseScore File"), compatibility text naming older versions, C++ namespaces, identifiers and
  resource paths, QML module URIs, Muse Sounds / MuseSampler / MuseHub, functional upstream
  endpoints (update feeds, extension and sound downloads, the cloud), comments, tests, and the
  submodules.
- Not rewritten, and listed by the sync report or the docstring: the portable AppImage scripts,
  the PortableApps launcher, the WiX ProgIDs and installer names, the macOS signing identity, the
  man page prose, and the Info.plist document type names.

Run the check without changing anything:

    python3 tools/rebrand.py --check   # exit 1 and a list if anything would change

Run it on a checkout:

    python3 tools/rebrand.py            # rewrite this checkout (idempotent)
    python3 tools/rebrand.py --root DIR # another checkout

A PATCH whose upstream text has moved prints a warning. Treat that as upstream having changed the
code there and look at the code before accepting the result.

## Licence obligations (GPL-3.0)

- Every binary we distribute comes with the complete corresponding source for that version
  (this repository, at the tag we built). Publish it before or with the binary.
- Keep all copyright and licence notices in the source: the SPDX headers, the copyright lines and
  LICENSE.txt. The rebrand does not touch them.
- Mark what we changed. NOTICE-EIGIND.md says that this is a modified version of MuseScore Studio.
- Upstream's GPL-3.0 covers the code; the MuseScore name and logo are trademarks of MuseScore
  Limited and are not licensed by it. Never use the MuseScore name or logo as our product name,
  icon or installer branding. Describe the origin in text only ("a fork of MuseScore Studio").

## Submodules

`muse` (muse_framework), `muse_deps` and `dev-docs` are git submodules. We do not change their
contents: a fork would have to host those repositories too. Changes that seem to belong there go
into the top-level repository, or are listed as an upstream request.

Check out the submodules before a build, in the main checkout (not in a worktree):

    git submodule update --init --recursive

## Checks to run after a sync or a rebrand

    python3 tools/rebrand.py --check
    git grep -n -I -i -E 'musescore studio|musescore\.(org|com)' -- . ':!docs' ':!tools' ':!NOTICE-EIGIND.md' ':!LICENSE.txt'

The build and test commands are the usual CMake ones (see CONTRIBUTING.md and README.md); they are
not run by these scripts.
