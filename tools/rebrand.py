#!/usr/bin/env python3
"""Apply the Eigind Score branding to an upstream MuseScore Studio source checkout.

Eigind Score is a fork of MuseScore Studio (https://github.com/musescore/MuseScore, GPL-3.0-only).
tools/sync-upstream.sh runs this on every new upstream tree before merging it, so everything here
survives the next upstream merge. It is idempotent: running it on our own tree changes nothing.

What it changes:

- version.cmake: the human and machine names, the GUI identifier is.olibuijr.eigind.score and
  EIGIND_SCORE_VERSION. MUSE_APP_VERSION_* stay upstream's (file and plugin compatibility).
- the program: eigind-score on Linux and BSD, EigindScore on Windows and macOS (src/app/CMakeLists.txt).
  Upstream's musescore and mscore symlink aliases are not installed (they would clash with MuseScore).
  The resources folder becomes share/eigind-score-X.Y (SetupConfigure.cmake).
- Linux desktop integration: the .desktop, AppStream and MIME files are renamed after the app id.
  The upstream id org.musescore.MuseScore is replaced everywhere in buildscripts/packaging, so Exec,
  Icon, the desktop file id, the AppStream id and the installed icon name all agree. The Wayland app id
  (QGuiApplication::setDesktopFileName in src/app/main.cpp) is the same id plus MUSE_APP_INSTALL_SUFFIX.
- settings and data: organisation "Eigind" and domain olibuijr.com in src/app/main.cpp. The app name
  stays EigindScore plus the major version, so QSettings files and data folders are separate from an
  installed MuseScore.
- user-visible text: "MuseScore Studio" becomes "Eigind Score" in string literals of src (not in
  comments, not in tests), in share/locale/*.ts (source and translation text, so lookups keep
  matching the code), in the packaging files listed in PHRASE_FILES and in the AppStream and desktop
  descriptions (APP_WORD). "MuseScore.org" link text becomes the help address.
- links: musescore.org and handbook.musescore.org pages, and the musescore/MuseScore issue tracker,
  become https://apps.olibuijr.com/score. The upstream repository becomes github.com/olibuijr/eigind-score.
  Code only: comment lines and the comment part of a line keep upstream's links, since they document
  upstream issues (see urls()).
- online services: the update check (MUSE_MODULE_UPDATE) and crash uploads (MUSE_MODULE_DIAGNOSTICS_CRASHPAD_CLIENT)
  are switched off as defaults in SetupConfigure.cmake. The cloud modules stay as upstream has them:
  musescore.com and audio.com cloud features remain available. src/project uses the musescore.com
  service without null checks, so MUSE_MODULE_CLOUD_MUSESCORECOM OFF crashes the app at start. The WEB
  and VTEST configurations turn the cloud module off.
- upstream CI workflows (.github/workflows) are removed.

What it keeps on purpose:

- copyright and licence headers, LICENSE.txt, the MuseScore-Studio-CLA-applies marker;
- file formats and extensions (.mscz, .mscx, "MuseScore File", "MuseScore 3 file", the
  application/x-musescore MIME types, the musescore:// URL scheme, the Windows ProgIDs);
- compatibility text that names the version a file was made with ("This file was last saved in MuseScore %1",
  KEEP_PHRASES, also in share/locale/*.ts) and older versions ("MuseScore 3", "saved in MuseScore version 2.x");
- C++ namespaces and identifiers, CMake targets, QML module URIs (MuseScore.AppShell), resource
  paths, the "MuseScore Basic" sound profile, Muse Sounds, MuseSampler and MuseHub;
- functional upstream endpoints: the musescore.com cloud, updates.musescore.org, the extension and
  sound feeds on s3.amazonaws.com, the Windows portable launcher downloads;
- comments, docs/, dev-docs/, tools/, and the muse/ and muse_deps/ submodules (a fork cannot change
  submodule contents, see docs/upstream.md).

Known gaps, reported by the sync script rather than rewritten: the portable AppImage scripts (their
musescore aliases), the PortableApps launcher, the WiX ProgIDs and installer name, the macOS signing
identity, the man page prose and the Info.plist document type names.

    python3 tools/rebrand.py            # rewrite this checkout
    python3 tools/rebrand.py --check    # exit 1 if anything would change
    python3 tools/rebrand.py --root DIR # another checkout (tools/sync-upstream.sh uses this)

Every PATCH is applied to a file that still has the upstream text. When the upstream text is gone
and ours is not there either, the script prints a warning: upstream moved that code, so look at it
again before trusting the result.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

HUMAN = "Eigind Score"
MACHINE = "EigindScore"
PROGRAM = "eigind-score"
ORG = "Eigind"
ORG_DOMAIN = "olibuijr.com"
APP_ID = "is.olibuijr.eigind.score"
UPSTREAM_ID = "org.musescore.MuseScore"
HELP = "https://apps.olibuijr.com/score"
REPO = "https://github.com/olibuijr/eigind-score"

# Files renamed on this checkout: old path -> new path. Keys of PATCHES and the rules use the new path.
RENAMES = {
    "buildscripts/packaging/Linux+BSD/org.musescore.MuseScore.desktop.in": f"buildscripts/packaging/Linux+BSD/{APP_ID}.desktop.in",
    "buildscripts/packaging/Linux+BSD/org.musescore.MuseScore.appdata.xml.in": f"buildscripts/packaging/Linux+BSD/{APP_ID}.appdata.xml.in",
    "buildscripts/packaging/Linux+BSD/musescore.xml.in": f"buildscripts/packaging/Linux+BSD/{PROGRAM}.xml.in",
    "buildscripts/packaging/Linux+BSD/mscore.1.in": f"buildscripts/packaging/Linux+BSD/{PROGRAM}.1.in",
}
DESKTOP = f"buildscripts/packaging/Linux+BSD/{APP_ID}.desktop.in"
APPDATA = f"buildscripts/packaging/Linux+BSD/{APP_ID}.appdata.xml.in"
SETUP_APPIMAGE = "buildscripts/packaging/Linux+BSD/SetupAppImagePackaging.cmake"

# Upstream's CI. A fork runs its own.
CI_DIRS = (".github/workflows/",)

# The online-services block in SetupConfigure.cmake. OLD_ONLINE_BLOCK and CLOUD_ONLINE_BLOCK are what earlier
# versions of this script wrote; UPGRADES replaces them in place, so a tree that already has either ends with
# ONLINE_BLOCK (no duplicate, no warning).
ONLINE_BLOCK = (
    "# Eigind Score: no update check against updates.musescore.org and no crash uploads.\n"
    "# The cloud modules stay as upstream has them: src/project uses the musescore.com service without null checks.\n"
    "set(MUSE_MODULE_UPDATE OFF)\n"
    "set(MUSE_MODULE_DIAGNOSTICS_CRASHPAD_CLIENT OFF)\n"
)
OLD_ONLINE_BLOCK = (
    "# Eigind Score: no upstream online services by default (update check, crash uploads, musescore.com cloud).\n"
    "set(MUSE_MODULE_UPDATE OFF)\n"
    "set(MUSE_MODULE_DIAGNOSTICS_CRASHPAD_CLIENT OFF)\n"
    "set(MUSE_MODULE_CLOUD OFF)\n"
)
CLOUD_ONLINE_BLOCK = (
    "# Eigind Score: no upstream online services by default (update check, crash uploads, the musescore.com account).\n"
    "# The cloud module stays on: the desktop QML needs its types even without musescore.com.\n"
    "set(MUSE_MODULE_UPDATE OFF)\n"
    "set(MUSE_MODULE_DIAGNOSTICS_CRASHPAD_CLIENT OFF)\n"
    "set(MUSE_MODULE_CLOUD_MUSESCORECOM OFF)\n"
)
UPGRADES = [
    ("SetupConfigure.cmake", OLD_ONLINE_BLOCK, ONLINE_BLOCK),
    ("SetupConfigure.cmake", CLOUD_ONLINE_BLOCK, ONLINE_BLOCK),
]

# Exact edits: (file, upstream text, our text). Each is applied to every occurrence in that file.
PATCHES = [
    # Names and identifiers.
    ("version.cmake",
     'set(MUSE_APP_NAME_HUMAN_READABLE "MuseScore Studio")\nset(MUSE_APP_NAME_MACHINE_READABLE "MuseScoreStudio")\n',
     f'set(MUSE_APP_NAME_HUMAN_READABLE "{HUMAN}")\nset(MUSE_APP_NAME_MACHINE_READABLE "{MACHINE}")\n'
     "# Our own version. The MUSE_APP_VERSION_* values above stay upstream's: they decide file and plugin compatibility.\n"
     'set(EIGIND_SCORE_VERSION "0.1.0")\n'),
    ("version.cmake",
     "set(MUSE_APP_GUI_IDENTIFIER org.musescore.${MUSE_APP_NAME_MACHINE_READABLE}${MUSE_APP_VERSION_MAJOR})",
     f"set(MUSE_APP_GUI_IDENTIFIER {APP_ID})"),
    # Program file names: eigind-score on Linux and BSD, EigindScore on Windows, macOS and WASM.
    ("src/app/CMakeLists.txt", "set(EXECUTABLE_NAME mscore)", f"set(EXECUTABLE_NAME {PROGRAM})"),
    ("src/app/CMakeLists.txt",
     "    set(EXECUTABLE_NAME ${MUSE_APP_NAME_MACHINE_READABLE}${MUSE_APP_VERSION_MAJOR})",
     "    set(EXECUTABLE_NAME ${MUSE_APP_NAME_MACHINE_READABLE})"),
    ("src/app/CMakeLists.txt",
     "    set(MACOSX_BUNDLE_GUI_IDENTIFIER ${MUSE_APP_GUI_IDENTIFIER})",
     "    set(EXECUTABLE_NAME ${MUSE_APP_NAME_MACHINE_READABLE})\n"
     "    set(MACOSX_BUNDLE_GUI_IDENTIFIER ${MUSE_APP_GUI_IDENTIFIER})"),
    ("src/app/CMakeLists.txt", "    set(EXECUTABLE_NAME MuseScoreStudio)", f"    set(EXECUTABLE_NAME {MACHINE})"),
    ("SetupConfigure.cmake",
     'set(MUSE_APP_INSTALL_RESOURCES_LOCATION "mscore.app/Contents/Resources")',
     f'set(MUSE_APP_INSTALL_RESOURCES_LOCATION "{MACHINE}.app/Contents/Resources")'),
    # The macOS bundle the bundled dependency dylibs go into, and the program executable the dev run starts.
    ("buildscripts/cmake/SetupDependencies.cmake",
     "extdeps_install_consumed(MACOS_BUNDLE mscore.app)",
     f"extdeps_install_consumed(MACOS_BUNDLE {MACHINE}.app)"),
    ("build.cmake",
     'fn__set_default(MSCORE_EXECUTABLE "mscore.app/Contents/MacOS/mscore")',
     f'fn__set_default(MSCORE_EXECUTABLE "{MACHINE}.app/Contents/MacOS/{MACHINE}")'),
    ("SetupConfigure.cmake",
     'set(MUSE_APP_INSTALL_RESOURCES_LOCATION "share/mscore${MUSE_APP_INSTALL_SUFFIX}-${MUSE_APP_VERSION_MAJ_MIN}")',
     f'set(MUSE_APP_INSTALL_RESOURCES_LOCATION "share/{PROGRAM}${{MUSE_APP_INSTALL_SUFFIX}}-${{MUSE_APP_VERSION_MAJ_MIN}}")'),
    # Online services: off by default for this fork (the WEB and VTEST configurations already do this).
    ("SetupConfigure.cmake",
     "if (WIN_PORTABLE)\n    set(MUSE_MODULE_UPDATE OFF)\nendif()\n",
     "if (WIN_PORTABLE)\n    set(MUSE_MODULE_UPDATE OFF)\nendif()\n"
     "\n" + ONLINE_BLOCK),
    # Wayland app id: must be the basename of the installed desktop file (is.olibuijr.eigind.score + suffix).
    ("src/app/main.cpp",
     'QGuiApplication::setDesktopFileName("org.musescore.MuseScore" MUSE_APP_INSTALL_SUFFIX);',
     f'QGuiApplication::setDesktopFileName("{APP_ID}" MUSE_APP_INSTALL_SUFFIX);'),
    # Settings and data folders: our organisation, so an installed MuseScore never shares them.
    ("src/app/main.cpp",
     'QCoreApplication::setOrganizationName("MuseScore");',
     f'QCoreApplication::setOrganizationName("{ORG}");'),
    ("src/app/main.cpp",
     'QCoreApplication::setOrganizationDomain("musescore.org");',
     f'QCoreApplication::setOrganizationDomain("{ORG_DOMAIN}");'),
    # Linux launcher name: the product name (upstream used the short "MU 5.0" for development builds).
    (SETUP_APPIMAGE,
     'set(DESKTOP_LAUNCHER_NAME "MU ${MUSE_APP_VERSION_MAJ_MIN}") # Muse X.Y',
     'set(DESKTOP_LAUNCHER_NAME "${MUSE_APP_NAME_HUMAN_READABLE}")'),
    (SETUP_APPIMAGE,
     'set(DESKTOP_LAUNCHER_NAME "${MUSE_APP_NAME_HUMAN_READABLE} ${MUSE_APP_VERSION_MAJ_MIN}") # Muse X.Y',
     'set(DESKTOP_LAUNCHER_NAME "${MUSE_APP_NAME_HUMAN_READABLE}")'),
    (SETUP_APPIMAGE, "set(MAN_NAME mscore)", f"set(MAN_NAME {PROGRAM})"),
    (SETUP_APPIMAGE, "musescore.xml.in", f"{PROGRAM}.xml.in"),
    (SETUP_APPIMAGE, "musescore${MUSE_APP_INSTALL_SUFFIX}.xml", f"{PROGRAM}${{MUSE_APP_INSTALL_SUFFIX}}.xml"),
    ("buildscripts/packaging/Linux+BSD/mscore.1.preview.sh", "share/mscore-4.0", f"share/{PROGRAM}-4.0"),
    # Windows and macOS packaging names.
    ("buildscripts/packaging/Windows/SetupWindowsPackaging.cmake",
     'set(CPACK_PACKAGE_VENDOR "MuseScore Limited")', f'set(CPACK_PACKAGE_VENDOR "{ORG}")'),
    ("buildscripts/packaging/macOS/package.sh", 'APP_NAME="MuseScore Studio"', f'APP_NAME="{HUMAN}"'),
    ("buildscripts/packaging/macOS/package.sh", 'VOL_NAME="MuseScore-Studio"', 'VOL_NAME="Eigind-Score"'),
    ("buildscripts/packaging/macOS/package.sh", "mscore.app", f"{MACHINE}.app"),
    ("buildscripts/packaging/macOS/package.sh", "Contents/MacOS/mscore", f"Contents/MacOS/{MACHINE}"),
    # AppStream: the developer and the product description (the name and links are rewritten below).
    (APPDATA,
     '<developer id="org.musescore">\n        <name>MuseScore Limited</name>',
     f'<developer id="is.{ORG_DOMAIN.split(".")[0]}">\n        <name>{ORG}</name>'),
    (APPDATA,
     "MuseScore can upload scores directly to the score sharing site musescore.com. Program support is provided on musescore.org.",
     f"{HUMAN} is a fork of MuseScore Studio. Program support is provided on apps.olibuijr.com/score."),
    # Welcome dialog and MuseSounds promotion: MuseScore product promotion, off in Eigind Score.
    ("src/appshell/internal/appshellconfiguration.cpp",
     "settings()->setDefaultValue(WELCOME_DIALOG_SHOW_ON_STARTUP_KEY, Val(true));",
     "settings()->setDefaultValue(WELCOME_DIALOG_SHOW_ON_STARTUP_KEY, Val(false));"),
    ("src/appshell/internal/startupscenario.cpp",
     "bool StartupScenario::shouldShowWelcomeDialog(StartupModeType modeType) const\n{\n    if (!configuration()->welcomeDialogShowOnStartup()) {",
     "bool StartupScenario::shouldShowWelcomeDialog(StartupModeType modeType) const\n{\n    // Eigind Score: MuseScore's welcome dialog promotes MuseSounds Pro, so it is never shown.\n    // The checks below are upstream's and stay so that upstream syncs apply cleanly.\n    return false;\n\n    if (!configuration()->welcomeDialogShowOnStartup()) {"),
    ("src/musesounds/internal/musesoundsconfiguration.cpp",
     "settings()->setDefaultValue(CHECK_FOR_MUSESOUNDS_UPDATE_KEY, Val(true));",
     "settings()->setDefaultValue(CHECK_FOR_MUSESOUNDS_UPDATE_KEY, Val(false));"),
]

# Dotted id and file names, for packaging and build files (applied after PATCHES).
ID_RULES = [
    (UPSTREAM_ID, APP_ID),
    ("mscore@MUSE_APP_INSTALL_SUFFIX@", f"{PROGRAM}@MUSE_APP_INSTALL_SUFFIX@"),
    ("mscore${MUSE_APP_INSTALL_SUFFIX}", f"{PROGRAM}${{MUSE_APP_INSTALL_SUFFIX}}"),
]
ID_FILES = ("src/app/CMakeLists.txt", "share/icons/CMakeLists.txt")

# Phrases that name the product. Used on literals, the .ts catalogs and the whole-file list below.
PHRASES = [
    ("MuseScore Studio", HUMAN),
    ("MuseScore: Music Score Editor", f"{HUMAN}: Music Score Editor"),
    ("The MuseScore console application", f"The {HUMAN} console application"),
    ("MuseScore.org", "apps.olibuijr.com/score"),
]
PHRASE_FILES = (
    "buildscripts/packaging/macOS/package.sh",
    "buildscripts/packaging/Windows/SetupWindowsPackaging.cmake",
    "buildscripts/packaging/Windows/Installer/WIX.template.in",
)
# Phrases that name the version a FILE was made with (the migration text). They stay MuseScore: phrases() sets them
# aside while it rewrites the rest, then puts them back.
KEEP_PHRASES = ("This file was last saved in MuseScore %1",)
# AppStream and desktop text: "MuseScore" as the product name, not MuseScore Limited or Studio, not an id.
APP_WORD = re.compile(r"(?<![\w./:@-])MuseScore(?![\w@]|\s+(?:Limited|Studio))")
APP_WORD_FILES = (DESKTOP, APPDATA)

# Links. Help, forum, handbook and the issue tracker go to our help page. Functional endpoints live
# on other hosts (updates., s3., extensions., utils., convertor.) and do not match.
MUSESCORE_ORG = re.compile(r"https?://(?:www\.|handbook\.)?musescore\.org(?:/[^\s\"'<>\\)]*[^\s\"'<>\\).,])?")
GITHUB_ISSUES = re.compile(r"https://github\.com/musescore/MuseScore/issues(?:/[^\s\"'<>\\)]*[^\s\"'<>\\).,])?")
GITHUB_REPO = re.compile(r"https://github\.com/musescore/MuseScore(?![\w/-])")

# Source files whose string literals carry the product name (comments are left alone).
LITERAL_SUFFIXES = (".cpp", ".h", ".hpp", ".mm", ".qml", ".js")
ARTICLE = re.compile(r"(?<![A-Za-z0-9_])([Aa]) (?=" + re.escape(HUMAN) + r"(?![A-Za-z0-9_]))")

# What this script reads. Submodules (muse/, muse_deps/, dev-docs/) and our own docs and tools never match.
TEXT_DIRS = ("src/", "buildscripts/packaging/", "share/icons/", "share/locale/")
# buildscripts/cmake/SetupDependencies.cmake holds the macOS bundle that installed dependencies go into (a PATCH below).
TEXT_ROOT_FILES = ("CMakeLists.txt", "SetupConfigure.cmake", "build.cmake", "version.cmake",
                   "buildscripts/cmake/SetupDependencies.cmake")
SKIP = ("muse/", "muse_deps/", "dev-docs/", "docs/", "tools/", ".github/")


def in_scope(rel):
    # Test fixtures (scores, expected output) are not ours to rebrand: their "/tests/" paths are skipped.
    return (not rel.startswith(SKIP) and "/tests/" not in rel
            and (rel.startswith(TEXT_DIRS) or rel in TEXT_ROOT_FILES))


def literal_spans(src, qml):
    """(start, end) of each string literal's contents in C++ or QML source, comments skipped."""
    spans = []
    for m in (QML_TOKEN if qml else CPP_TOKEN).finditer(src):
        for g in ("raw", "str", "str2"):
            if g in m.re.groupindex and m.group(g) is not None:
                spans.append((m.start(g), m.end(g)))
    return spans


CPP_TOKEN = re.compile(
    r'//[^\n]*|/\*.*?\*/'
    r'|(?<!\w)(?:u8|u|U|L)?R"(?P<delim>[^()\\\s]{0,16})\((?P<raw>.*?)\)(?P=delim)"'
    r'|"(?P<str>(?:\\.|[^"\\\n])*)"'
    r"|'(?:\\.|[^\\'\n])+'", re.S)
QML_TOKEN = re.compile(
    r'//[^\n]*|/\*.*?\*/'
    r'|"(?P<str>(?:\\.|[^"\\\n])*)"'
    r"|'(?P<str2>(?:\\.|[^\\'\n])*)'", re.S)


def phrases(text):
    held = {}
    for keep in KEEP_PHRASES:
        if keep in text:
            marker = f"\0{len(held)}\0"
            held[marker] = keep
            text = text.replace(keep, marker)
    for old, new in PHRASES:
        text = text.replace(old, new)
    for marker, keep in held.items():
        text = text.replace(marker, keep)
    return text


def article(text):
    return ARTICLE.sub(lambda m: m[1] + "n ", text)


# A comment starts at // or /* ("https://" does not: its // follows a colon). Lines that start with #, * or //
# are comments and are left alone; in a code line only the part before a comment is rewritten.
COMMENT_START = re.compile(r"(?<!:)//|/\*")


def urls(text):
    out = []
    for line in text.splitlines(keepends=True):
        if line.lstrip().startswith(("#", "*")):
            out.append(line)
            continue
        m = COMMENT_START.search(line)
        code, comment = (line[:m.start()], line[m.start():]) if m else (line, "")
        out.append(url_links(code) + comment)
    return "".join(out)


def url_links(text):
    text = MUSESCORE_ORG.sub(HELP, text)
    text = GITHUB_ISSUES.sub(HELP, text)
    return GITHUB_REPO.sub(REPO, text)


def literals(src, qml):
    out, last = [], 0
    for a, b in literal_spans(src, qml):
        out += [src[last:a], article(phrases(src[a:b]))]
        last = b
    out.append(src[last:])
    return "".join(out)


TS_SOURCE = re.compile(r"(<source>)(.*?)(</source>)", re.S)
TS_TRANSLATION = re.compile(r"(<translation(?: [^>]*)?>)(.*?)(</translation>)", re.S)


def catalog(text):
    text = TS_SOURCE.sub(lambda m: m[1] + article(phrases(m[2])) + m[3], text)
    return TS_TRANSLATION.sub(lambda m: m[1] + phrases(m[2]) + m[3], text)


def drop_ci_aliases(text):
    """Upstream installs musescore and mscore symlink aliases on Linux and FreeBSD. Ours would clash with MuseScore."""
    return re.sub(
        r"    # Install mscore executable[^\n]*\n    install\(CODE[^\n]*\n[^\n]*create_symlink[^\n]*\n",
        "    # Eigind Score installs no musescore alias: it would clash with an installed MuseScore.\n",
        text)


def drop_man_alias(text):
    return re.sub(r"# Create symlink alias for man pages.*?COMPONENT doc\)\n",
                  "# Eigind Score installs no musescore man page alias: it would clash with MuseScore.\n",
                  text, flags=re.S)


def apply_patches(key, text, warnings, seen):
    seen.add(key)
    for path, old, new in UPGRADES:
        if path == key and old in text:
            text = text.replace(old, new)
    for path, old, new in PATCHES:
        if path != key or new in text:
            continue  # already applied (new text present): idempotent
        if old in text:
            text = text.replace(old, new)
        else:
            warnings.append(f"{key}: patch not applied, upstream text changed: {old[:90]!r}")
    return text


def rebrand(root, check=False):
    root = Path(root)
    tracked = [f for f in subprocess.check_output(["git", "ls-files", "-z"], cwd=root).decode().split("\0") if f]
    changed, warnings, seen = [], [], set()

    for old, new in RENAMES.items():
        if (root / old).is_file() and not (root / new).exists():
            changed.append(f"{old} -> {new} (renamed)")
            if not check:
                (root / old).rename(root / new)

    for rel in tracked:
        key = RENAMES.get(rel, rel)
        if rel.startswith(CI_DIRS):
            if (root / rel).exists():
                changed.append(f"{rel} (removed)")
                if not check:
                    (root / rel).unlink()
            continue
        if not in_scope(key):
            continue
        # After a rename the file is at its new path; before it, at the old one (check mode).
        path = next((p for p in (root / key, root / rel) if p.is_file()), None)
        if path is None:
            continue
        try:
            before = path.read_bytes().decode()
        except UnicodeDecodeError:
            continue

        text = apply_patches(key, before, warnings, seen)
        if key.startswith("buildscripts/packaging/") or key in ID_FILES:
            for old, new in ID_RULES:
                text = text.replace(old, new)
        if key == "src/app/CMakeLists.txt" or key == SETUP_APPIMAGE:
            text = drop_ci_aliases(text)
            text = drop_man_alias(text)
        if key.endswith(".ts"):
            text = catalog(text)
        elif key.startswith("src/") and key.endswith(LITERAL_SUFFIXES) and "/tests/" not in key:
            text = literals(text, key.endswith(".qml"))
        if key in PHRASE_FILES:
            text = phrases(text)
        text = urls(text)
        if key in APP_WORD_FILES:
            text = APP_WORD.sub(HUMAN, text)

        if text != before:
            changed.append(key if key == rel else f"{key} (was {rel})")
            if not check:
                path.write_bytes(text.encode())
                if path != root / key:
                    path.rename(root / key)

    for path, *_ in PATCHES:
        if path not in seen and path not in RENAMES.values():
            warnings.append(f"{path}: file not in the tree")
    for w in warnings:
        print("rebrand: " + w, file=sys.stderr)
    print(f"{len(changed)} file(s) {'would change' if check else 'changed'}")
    for c in changed:
        print("  " + c)
    return changed


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--check", action="store_true", help="exit 1 if anything would change")
    args = parser.parse_args()
    sys.exit(1 if rebrand(args.root, args.check) and args.check else 0)
