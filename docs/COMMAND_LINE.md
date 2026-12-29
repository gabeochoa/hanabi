# The command line

Hanabi answers its commands from the app binary itself, so there's nothing
separate to download and the command can't drift from the app it talks to.
Settings → General → **Hanabi command** puts it on your PATH.

```bash
hanabi app [path]          # open a folder or file, defaulting to here
hanabi doctor [--dry-run]  # check local data and change nothing
hanabi doctor --fix        # repair what's provably broken
hanabi thread list            # threads and tokens as JSON, below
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

## Threads, in JSON

The same binary reads and drives threads for scripts. Every answer is JSON
on stdout — there's no `--json` flag, because a script shouldn't have to ask
to be spoken to properly — and every failure is JSON on stderr.

```bash
hanabi thread list [--limit 50]        # --limit 0 is the whole catalog
hanabi thread start [--title T] [--model M] [--effort E] [--harness H]
                    [--node N] [--fast] [--autocompact-pct P] <message>
hanabi thread send <id> [--apply after_tool_round|end_of_turn|interrupt]
                   <message>
hanabi thread show <id> [--messages 20]
hanabi thread show <id> --wait [--timeout 600] [--interval 2]
hanabi thread configure <id> [--model M] [--effort E] [--fast|--no-fast]
                        [--autocompact-pct P] [--clear-model] [--automatic]
hanabi usage <id>
```

`start` and `send` take the rest of the line as the message, or all of stdin
with `--stdin`. Both at once is refused rather than guessed at. A start whose
thread exists but whose message didn't land still prints the id, on stdout,
with a failing exit code, because the id is the one thing a script can't
recover from an error line.

The command builds its client the way the window does — the same code picks
the backend, so a remembered endpoint, a stored token, and Butterfly's
services all mean the same thing in a terminal. With nothing configured, the
thread commands refuse rather than serving the app's sample data as JSON that
looks exactly like real threads.

### Waiting, and the exit codes

`show --wait` polls the thread until the backend reports an outcome. A
pending question counts immediately, even under a live run, and so do the
server's blocked and waiting states. What the backend never reported stays
unknown and the wait times out: a title that happens to say "done" is a guess
the sidebar can make and an exit code can't.

| Code | Meaning |
|---|---|
| 0 | It worked, or the thread finished |
| 1 | The thread failed |
| 2 | The thread needs a person |
| 3 | The backend said no, or couldn't be reached |
| 64 | The command wasn't understood |
| 75 | The wait ran out of time |

Every poll re-attaches, so raise `--interval` for a long run rather than
leaning on the server.

### Tokens, and only tokens

`show` carries the thread's lifetime tokens, and `hanabi usage <id>` prints
them alone: input, output, cache reads and creation, children, the last call,
and the context occupancy. A field the backend didn't report doesn't appear,
and a backend that reports no accounting at all gives `"tokens": null`.

That's the whole of it, deliberately. No transport attributes tokens to a
date, so there's no "last week" to ask for — attaching to thousands of threads
and summing lifetimes still wouldn't answer it. Nothing carries a price or a
limit either, so Hanabi won't invent a cost from a table or a quota bar from
thin air. A date-bounded token read is a backend ask; when one exists, this
is where it'll land.

### What isn't here

Configuring offers the knobs the options patch carries, and starting adds
what only a create carries, a harness and a node. There's no working-directory
or output-schema flag, because the wire has nowhere to put one. A backend
without the options verb says so instead of accepting a change it won't make.

Settling stays in the app. It's a record in this Mac's settings store with no
server verb behind it, and the window holds that store, so a second process
editing it would lose whichever write landed first. `thread settle` says that
plainly rather than archiving a thread under settle's name.
