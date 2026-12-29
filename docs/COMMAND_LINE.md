# The command line

Hanabi answers two commands from the app binary itself, so there's nothing
separate to download and the command can't drift from the app it talks to.
Settings → General → **Hanabi command** puts it on your PATH.

```bash
hanabi app [path]          # open a folder or file, defaulting to here
hanabi doctor [--dry-run]  # check local data and change nothing
hanabi doctor --fix        # repair what's provably broken
hanabi --help
hanabi --version
```

## Installing it

The shim is two lines of shell in `~/.local/bin/hanabi`, pointing back at
the copy of Hanabi that installed it. That directory is yours outright, so
installing never asks for an admin password. macOS doesn't put it on PATH
by itself, and the same press appends one marked line to your shell profile
(`~/.zprofile` for zsh, `~/.bash_profile` for bash) when nothing in there
names the directory yet. It appends rather than rewriting, and a shell
Hanabi doesn't recognise gets no guess: the row tells you which directory to
add yourself.

The row reads the disk rather than remembering a press. A shim you deleted
in a terminal reads as not installed, one pointing at an app that's gone
offers **Repair**, and a file somebody else put at that path is named and
left alone. If another `hanabi` comes first in the PATH the app inherited,
the row names it.

Removing the command removes the shim and leaves the profile line. By then,
other tools may be relying on `~/.local/bin` being on PATH, so Hanabi can't
tell whether the line is still only its own.

## Opening a path

`hanabi app ~/work/orchard-notes` asks the running window for a new thread,
with the draft already naming the path and the caret ready for the rest of
the sentence. Nothing is sent. Hanabi starts first when it isn't running,
and an unsent kickoff draft stays where it was.

Hanabi has no project model, and creating a thread doesn't carry a working
directory to a backend. Opening a path therefore doesn't register a project
or promise that an agent will run in that folder; it saves you retyping a
path you were just standing in, and the draft stays yours to edit.

The request travels over a socket in `~/.local/state/hanabi/`, mode 0600,
beside Butterfly's. A URL scheme would have gone to whichever copy
LaunchServices registered last, and any web page could have offered the
link. This reaches the app running for your home, and nobody else can ask it
anything.

## Doctor

Doctor looks at the settings file, the backend config and token, Butterfly's
provider files, a control socket a crash may have left, and the command shim.
It honours `HANABI_CONFIG`, `HANABI_TOKEN_FILE` and `HANABI_PROVIDERS_DIR`,
because inspecting the default files while the app is pointed somewhere else
answers a question about another install.

A dry run is the default, and it changes nothing — it runs before the app's
startup creates any folders, so it can't leave an empty directory behind as
evidence. Each unreadable setting gets its own line, since one choice of the
wrong kind is enough for the loader to stop partway through the file:

```text
Hanabi doctor (dry run -- nothing changed)
  settings: quiet_start_minutes is a string, not a number -- the app can't read this setting
  `hanabi doctor --fix` would repair 1 of 1, backing up every file it edits first.
```

`--fix` is deliberately timid, because everything here is somebody's only
copy:

- Before editing a file, doctor copies it into a dated folder under
  `doctor-backups/` beside the settings file, and it prints where that is.
  If the backup can't be written, nothing changes.
- Unreadable settings come out one by one. Valid choices stay, and so does
  anything this build doesn't recognise, because a newer build may have
  written it.
- A settings file that won't parse at all isn't replaced. The choices in it
  are only in there, so doctor names it and leaves the repair to you.
- Config, token and provider files can hold credentials, so doctor names a
  broken one without quoting its contents and never edits it. A token other
  people can read is the exception: `--fix` tightens it to 0600, and doesn't
  back it up, because a backup would only be a second copy of a token.
- While Hanabi is running, settings stay as they are. The app would write
  its own copy back over a fix, so doctor says to quit it and run again.
- A stale control socket goes; a regular file sitting where the socket
  belongs doesn't.

Doctor exits 0 when nothing's left to report, 1 when problems remain, and 2
for a command it doesn't know. Typing `--fix --dry-run` is a dry run.
