# Changelog

Eigind Score is a modified version of MuseScore Studio (GPL-3.0).

## [0.1.0] - 2026-12-07

- First Eigind Score release, based on MuseScore Studio upstream commit 238c0b1f (the 5.0 development line). Writing, playback, parts, and import and export work as in upstream.
- New name, icon and app id: the program is called Eigind Score, with its own icon and the application id is.olibuijr.eigind.score.
- Its own settings and data folders (Eigind/EigindScore5), so it does not share settings with an installed MuseScore.
- No update check against MuseScore's servers, and no crash reports are uploaded.
- Local control channel: start with --control PORT and a token (EIGIND_SCORE_CONTROL_TOKEN or --control-token-file). It accepts app.ping, action.list, action.dispatch, project.open (opens older scores without the migration dialog), project.info, project.save, project.export (PDF, PNG, SVG, MusicXML, MIDI, MP3) and window.screenshot.
- Linux only for now.
