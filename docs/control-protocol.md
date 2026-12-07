# Eigind Score control protocol

Eigind Score can be driven by other programs (Eigind Launcher, scripts, tests) through a
loopback socket. It is the same house protocol as the other Eigind apps, with the subset of
methods below.

```sh
eigind-score --control 7981 [--control-token-file /path/to/token] [file.mscz]
```

The app listens on `127.0.0.1:<port>` only. It starts listening once startup has finished, or at
most about 5 seconds after launch, even if a first-run dialog is still open.

Each connection carries **newline-delimited JSON**: one request object per line, one reply line per
request, in order.

```text
request:  {"id": 1, "method": "project.info", "params": {...}, "token": "…"}
reply:    {"id": 1, "ok": true, "result": ...}
          {"id": 1, "ok": false, "error": "message"}
```

A line that is not JSON gets `{"id": null, "ok": false, "error": "bad JSON: …"}` and the
connection is closed.

## The token

The token is taken from the first of these that is set:

1. `--control-token-file <path>`: the file's contents, trimmed.
2. The environment variable `EIGIND_SCORE_CONTROL_TOKEN`.
3. Otherwise a new random token (32 bytes, hex) is made at launch and written to
   `<user app data>/control/<port>.token` with permissions 0600 (owner only). The launcher
   does this for its apps and passes the same token in the environment.

Tokens from 1 and 2 must be at least 32 characters, or the app does not listen.

The port is bound before the token file is written, so a second launch on a taken port leaves
the running app's token file alone. If the port can't be bound, or the token file can't be
written, the app logs a warning and does not listen.

A connection's **first** request must carry the token as `"token"`. A first request without it,
or with a wrong one, gets an error reply and the connection is closed before anything runs. Later
requests on the same connection may omit `"token"`; if they carry a wrong one, the connection is
closed. The comparison takes the same time whatever the tokens contain.

## Connections and limits

- At most **8** connections at once. A ninth is refused (closed at once).
- A connection that sends nothing for **5 s** before it authenticates is closed.
- After that, a connection that is idle for **60 s** is closed. The clock does not run while a
  request is being answered.
- A request line is limited to **32 MiB** before its newline. A longer one gets
  `{"id": null, "ok": false, "error": "message too large"}` and the connection is closed.
- Requests on one connection are answered in order; the next one runs when the previous reply has
  been sent.
- All methods run on the Qt main thread. A method whose work is asynchronous (opening, saving,
  exporting, dispatching a command) replies when the work is done.

## Methods

| Method | Params | Result |
| --- | --- | --- |
| `app.ping` | – | `{"app": "eigind-score", "version": "<app version>", "pid": N}` |
| `app.methods` | – | list of the method names above |
| `action.list` | – | list of `{"code", "title", "description"}` for every registered command (`code` is a `command://<module>/<path>` URI, e.g. `command://app/fullscreen`, `command://notation/view/zoom-in`) |
| `action.dispatch` | `{"action": "<code>", "args"?: {…}}` | `{"action": "<code>"}`; error `unknown action` if the code is not in `action.list` (the code must match it exactly) |
| `project.open` | `{"path": "/abs/file.mscz"}` | `{"open": true, "path", "title", "modified", "parts"}` (as `project.info`), sent when the project is open; error if it could not be opened, or after 60 s |
| `project.info` | – | `{"open": false}`, or `{"open": true, "path", "title", "modified", "parts"}` |
| `project.save` | `{"path"?: "/abs/file.mscz", "overwrite"?: bool}` | `{"path": …}`; saves in place, or to `path` when given. An existing file at `path` is an error unless `overwrite` is true, which removes it first |
| `project.export` | `{"path": "/abs/out.pdf"}` | `{"path": …, "files": [...]}`; the file type is taken from the extension (pdf, png, svg, musicxml, mid, mp3, …). Image formats write one file per page, see below. `files` lists the files written |
| `window.screenshot` | `{"path"?: "/abs/shot.png"}` | `{"path": …}`, or `{"png_base64": "…"}` when no path is given |
| `app.quit` | `{"save"?: bool}` | `{"quitting": true}`; the app quits on the next event-loop turn. With `save: true` the project is saved first, as `project.save` does (an error, and the app stays open, if it fails). Without it, unsaved changes are discarded and no question is asked. The app exits within about 3 seconds even when a dialog is open: after the quit is dispatched, any visible modal window or dialog is closed and the app exits. |

Arguments of `action.dispatch` are passed to the command as they are: JSON strings, numbers
and booleans. A bare action name such as `project/save` is taken as `command://project/save`.

`project.open` answers only when the project is really open (or has failed), so `project.info` is right after it. The old-file migration question is answered for that open with the dialog's default answers (migrate; Leland and Edwin on for files before 3.6, off for 3.6 files; percussion remapped), without being stored. The options saved in the settings are restored when the open ends. `project.open` refuses to run while another project is open in the window, because upstream would open a second window that the channel cannot follow, and it refuses files that do not exist.

`project.export` chooses the writer by the extension, as the Export dialog does, and writes the score as one file
when the format allows it (PDF, MusicXML, MIDI, audio). Image formats (`png`, `svg`) write **one file per page**, named as
upstream names them: `<dir>/<base>-<N>.<ext>`, with N counting from 1. A multi-page image export first removes any existing `<dir>/<base>-<N>.<ext>` files in that
folder (N one or more digits), whatever the score's page count. A score of one page is written to the path given. For
example, `/home/me/out.png` of a three-page score is written as `/home/me/out-1.png`, `/home/me/out-2.png` and
`/home/me/out-3.png`. The reply's `path` is the path given; `files` lists the files that exist after the export, which
are the page files (or the one path).

Audio formats (`mp3`, `wav`, `ogg`, `flac`) need the audio engine to be running and the score's playback to be ready: the two conditions the audio writer waits for. When both hold, the export runs at once. Otherwise the call waits, polling them every 200 ms for at most 15 seconds, without touching any file. If they become ready in that time, the export runs and answers as usual. If not, the call answers the error `audio export needs a working audio output device (the audio engine did not start)` and nothing is written. Only one audio export can wait at a time: a second one answers `another audio export is already waiting for the audio engine`. (The audio driver's state alone is not used, since a driver that failed to open still reports as open.)

The channel never waits on a dialog for an export. Before exporting, it works out the files the export will write and:

- answers an error if a file's folder is missing or not writable (`cannot write to <dir>`), since a failed write would ask to retry;
- removes the files that already exist (the page files of an image export, whatever the page count, or the one path), since upstream
  would ask whether to replace them. The same happens for a one-file export, as upstream replaces that file without asking;
- answers an error if one of the files is a folder.

The export then runs with no question left to ask. A write that still fails part-way (a full disk, for example) is not checked
for beforehand: upstream asks whether to retry, and the call waits for a person to answer it.

Dialogs are not shown by design. `project.save` answers an error instead of waiting when the save would need a dialog:
the project has problems that block a save (`canSave`), a project that was never saved has no path given, a cloud project is
saved without a path, or `path` is an existing file and `overwrite` is not true. With `overwrite: true`, the existing file is
removed before the save. A save that fails after that (a write error) still shows upstream's warning dialog, which this
channel does not answer; the folder check covers the common case of a folder that cannot be written.

`app.quit` never waits on the unsaved-changes question. Without `save: true` it marks the project as saved, so the changes are
lost; with it, the project is saved first. Unsaved changes are discarded unless `save` is true. Dialogs never hold the quit: the app exits within about 3 seconds even when a dialog is open. The window's close button still asks that question, since it is not the control
channel's quit.

Dialogs that a `project.open` can still show, because upstream has no silent answer for them: a file saved by a newer version, a file that is too old or corrupted (these ask whether to open anyway, so the call waits and then times out after 60 s), and a file that cannot be read (an error dialog; the call answers with an error). The dialog stays on screen until a person closes it. The MuseSounds or MuseSampler update notice can also appear after an open; this was not checked.

## Example

```sh
tools/control-client.py 7981 app.ping
tools/control-client.py 7981 project.open '{"path": "/home/me/Scores/Test.mscz"}' --token-file <path to the token file>
tools/control-client.py 7981 window.screenshot '{"path": "/tmp/score.png"}'
```

`tools/control-client.py PORT METHOD [JSON_PARAMS] [--token T | --token-file F]` (Python 3,
standard library only) prints the reply. The token defaults to `EIGIND_SCORE_CONTROL_TOKEN`.
It exits with 0 when the reply is ok, 1 when it is not, and 2 on usage errors.

## Code

The channel is in `src/app/internal/eigindcontrol/`: `controlserver.cpp` (socket, token,
limits) and `controlmethods.cpp` (methods). It is started from `MuseScoreGuiApp` once the
startup scenario has run, or about 5 seconds after launch at most, whichever comes first, and
lives as long as the application.
