# Butterfly

Butterfly is the small separate process that holds every service Hanabi talks
to, and it carries the traffic as well. The client is told exactly one thing,
where Butterfly is, and Butterfly answers with the services it serves. A
model server on this Mac, Muse, a journal backend and a second Butterfly on a
studio machine all arrive through that one door, so the window doesn't need a
separate rule for reaching each of them.

It's a process of its own for a practical reason. The configuration and the
keys then live outside the client, another machine can serve its own models
without Hanabi running there, and the client still behaves exactly as it did
before when nobody names a Butterfly. That last part matters: without
`HANABI_BUTTERFLY_URL` and without the helper in an app bundle, the mock, the
gates and a plain local settings file don't reach the new code at all.

You don't usually start it by hand. `make run`, `make live` and `make muse`
reuse a healthy Butterfly on `127.0.0.1:18620` or start one detached, and the
packaged app starts its bundled helper the same way. `zig build butterfly`
does just that step, for when you'd rather look at the service without a
window. A launch whose Butterfly won't start says so and goes direct, the way
it went before Butterfly existed. A Butterfly you named yourself in
`HANABI_BUTTERFLY_URL` gets stricter treatment: if it doesn't answer, Hanabi
shows an unavailable backend and says why, and it never quietly substitutes
sample data for the services you asked for.

Settings > Connection lists what Butterfly is serving. **Connect Service…**
opens a sheet with four templates, a test that asks the service whether it's
really there, and a Save that puts the new section in the sidebar without a
relaunch. The sheet asks for the least each kind needs; the files below are
for everything else, and for people who'd rather write JSON than fill in a
form.

## One service to a file

Providers live in `~/.config/hanabi/providers/`, one JSON file each.
`HANABI_PROVIDERS_DIR` or `--providers-dir` moves the folder. Every file
carries `id`, `name` and `kind`, and the id may use letters, digits, dots,
dashes and underscores, up to 64 characters. `mock`, `environment` and
`default` are reserved, and a path-shaped id is refused, because the id
becomes a filename when onboarding saves one.

A file Butterfly can't use drops on its own. The service list in Settings says
what was wrong with it, without repeating what you wrote, and the rest of your
services keep working. Dropping a file in the folder is the whole install
step as far as Butterfly is concerned; an already-open window picks it up when
you press **Reload services**, and the next launch simply finds it there.

### A local or hosted model server

```json
{
  "id": "local-models",
  "name": "Local models",
  "kind": "openai_compat",
  "base_url": "http://127.0.0.1:8000/v1",
  "api_key_env": "LOCAL_MODELS_API_KEY",
  "models": ["big-one", "fast-one"]
}
```

`base_url` is the root of the widely used OpenAI-shaped chat completions API,
and `model` or `models` names what to ask it for; the first model is the
default when `model` stays out. Plain http is allowed beyond loopback here,
unlike in the client, because a model server on your own network is much of
the point and the client only ever sees Butterfly's address. Credentials, a
query and a fragment still stay out of the address.

The key comes from exactly one of `api_key_env`, `api_key_file` or `api_key`,
and a server that needs no key names none of them. Prefer the first two.
Butterfly reads the key at request time, injects it on the way out, and cuts
it out of anything the server echoes back, so the client never holds a key and
no log line contains one. The environment that matters is Butterfly's own,
which is worth remembering with the sheet: the key env var you type there has
to be set where Butterfly runs, not where the window happened to launch. An
unset variable means no key rather than an error, while a key file that can't
be read says so when the service is tested or used.

`send_chat_id` exists for bridges that keep conversations of their own, and
Butterfly accepts it only for a server on the same machine. A hosted server
gets the history and the key, and nothing about how Hanabi files the chat.

### Muse

```json
{
  "id": "muse",
  "name": "Muse",
  "kind": "muse"
}
```

That much is enough, because Muse defaults to the Gadget bridge on
`http://127.0.0.1:18610/v1` and to its usual model. `base_url`, `model`,
`models` and the key fields from the section above all work when your bridge
lives somewhere else, and a loopback bridge gets `send_chat_id` unless you say
otherwise. Completions and models proxy like any other provider, and so do the
Spaces and widget-state routes, which the client derives from the base address
and would otherwise point at a prefix of Butterfly that serves neither.

`make muse` still does the pairing, the import and the bridge launch, then
hands Butterfly a service like this one before the window opens. The Muse
chapter of [CHAT_PROVIDERS.md](CHAT_PROVIDERS.md) covers the bridge itself.

### A journal backend

```json
{
  "id": "live",
  "name": "Live",
  "kind": "pelican",
  "type": "journal",
  "host": "socket.example.com",
  "mint_host": "mint.example.local",
  "verifier": "service:example.journal",
  "app_id": "1234567890123456",
  "proxy_host": "127.0.0.1",
  "proxy_port": 10054,
  "validity_secs": 10800
}
```

The fields are the ones a `.settings.json` endpoint already uses, with `kind`
added, and [SERVER_API.md](SERVER_API.md) is where their meanings live. The
optional socket fields all pass through with the same validation the client
applies: `web_origin` and `web_verifier` together, `web_base_url`,
`credential_kind`, `credential_header`, `auth_cookie`, `csrf_header`,
`app_id_header`, `app_id_state_header`, `error_code_header`, `mint_path`,
`file_image_path`, and the `wire_names`, `wire_aliases`, `wire_prefixes`,
`wire_tokens`, `wire_queries` and `link_preview_urls` maps.

Butterfly runs a TCP forward-proxy listener for each journal provider and
rewrites the proxy address in its discovery document to itself, then forwards
bytes to the configured upstream proxy without looking at them. Asks, cards and
streaming keep their full fidelity because nothing is translated. The first
listener takes port 18621 when it's free, the rest take ephemeral ports, and
discovery reports the address that actually opened.

An HTTP endpoint is the same kind with `"type": "http"`, a `base_url`, and an
optional `token` and `web_base_url`. It keeps pointing at its own origin
rather than proxying through Butterfly, because the HTTP client derives its
auth routes from that origin and a path prefix would quietly break signing in.
Its token therefore still reaches the client, unlike a model server's key.

### Another Butterfly

```json
{
  "id": "studio",
  "name": "Studio",
  "kind": "butterfly_remote",
  "url": "http://studio.example.ts.net:18620",
  "token_env": "STUDIO_BUTTERFLY_TOKEN"
}
```

The local Butterfly fetches the studio's discovery and folds its chat services
in under prefixed ids, so an `ollama` over there becomes `studio--ollama` here
and stands in the sidebar as **STUDIO · OLLAMA**. Completions proxy through
both Butterflies and never straight to the server behind the remote, which is
what keeps the studio's keys on the studio. The remote's journal endpoints
appear as selectable endpoints with their proxy still pointing at the remote
Butterfly, while its HTTP endpoints stay home, token and auth origin included.
`token`, `token_env` and `token_file` name the remote's bearer token, one
spelling at a time, exactly as the key fields do.

Federation goes one hop. A remote's own remotes are left out, and the service
list says how many didn't come across, because a second hop would make the
client's services depend on machines nobody here named.

## The older settings file still works

Butterfly reads `.settings.json` beside the providers folder when one is there
(`--settings`, or `HANABI_SETTINGS_JSON`; `--settings none` skips it). Its
`endpoints[]` become pelican services and its `chat_providers[]` become Muse or
model-server services, while `default_endpoint`, `web_panels`, `stores`,
`layout_file` and the appearance keys pass through untouched. That's why an
existing setup doesn't need migrating: the launch scripts hand Butterfly the
same file they always validated, and your windows and theme arrive with the
services.

The providers folder wins when both name the same id. A file you dropped in
today is a newer decision than a row in a settings file you may not have opened
in months. Butterfly also judges the legacy file one row at a time, where the
client refuses a whole file over one bad endpoint, so a typo from last year
costs that row and nothing else.

## A Butterfly on another machine

Butterfly is one standard-library Python script, Python 3.9 and up, with
nothing to install. Copy `scripts/butterfly.py` to the studio Mac or the Linux
box, put that machine's provider files in its providers folder, and run it
there:

```bash
export HANABI_BUTTERFLY_TOKEN="$(cat ~/.config/hanabi/studio.token)"
python3 butterfly.py start \
  --listen 100.101.102.103:18620 \
  --name Studio \
  --providers-dir ~/.config/hanabi/providers
```

`100.101.102.103` stands for the machine's own Tailscale address, from
`tailscale ip -4`. Listening on that address rather than everywhere keeps the
port on the private network and off the office LAN, and the client accepts
plain http to a `*.ts.net` name or a 100.64/10 address for exactly this case,
since the tunnel under it is already encrypted and authenticated. From here,
the `butterfly_remote` file above is the whole connection; you can also point
`HANABI_BUTTERFLY_URL` straight at the studio if that machine should hold all
of your services, and the same token goes in `HANABI_BUTTERFLY_TOKEN` where
Hanabi launches.

Keep it running with whatever the machine already uses, launchd on a Mac or a
user unit under systemd on Linux, and give that job the environment your
provider files name. The process prints one JSON line when it's ready, with the
addresses it really bound, which is what scripts parse. `butterfly.py status`,
`providers` and `reload` ask a running instance over its Unix socket when
there's one, or over `--url` when there isn't.

## Tokens, sockets and reloads

`--token` or `HANABI_BUTTERFLY_TOKEN` guards every HTTP route on both
transports with a bearer token. Listening beyond loopback without one refuses
to start, because anyone who can reach the port could otherwise spend your
provider keys and rewrite your services; `--allow-open` says the network is
trusted and starts anyway, loudly. Butterfly's token isn't a provider key and
never becomes one. The client may hold the token for the Butterfly it talks to
directly, and Butterfly strips it before anything goes to a model server.

The pelican forward proxy deserves its own sentence, since raw bytes can't
carry a token. When that listener sits beyond loopback, Butterfly warns at
startup, and the honest answer is to keep the port on a network you trust.

One handler serves TCP and a Unix socket at
`~/.local/state/hanabi/butterfly.sock` (`--socket none` disables it). The client
uses the port; the socket is for the command line and anything local that would
rather not hold one. A second Butterfly that finds the socket already held
serves TCP alone and says so, instead of refusing to start.

Configuration reloads by checking file times and sizes on each request. That's
cheap, it needs no watcher thread, and an edited file is live on the next
discovery or completion. A journal provider that appears gains a forward-proxy
listener, one that goes away loses its listener, and one whose upstream changed
keeps its port and retargets, so a client holding yesterday's discovery
document still lands somewhere true. `POST /api/butterfly/reload` and the
window's **Reload services** force the same re-read and rebuild the sidebar
from it.

The HTTP surface is small enough to name. `GET /api/butterfly/health`,
`/settings` and `/providers` report; `POST /test`, `/providers`, `/reload`, `/diagnose` and `/machines`
are what the sheet and the machine list call, and `GET /status` is the
diagnosis without the services; `/p/<id>/v1/models` and `/p/<id>/v1/chat/completions`
carry a chat service, with the reply streamed chunk by chunk and the server's
status and error sentence preserved, minus any key it echoed. The discovery
document at `/settings` has exactly the shape the client's settings parser
already accepts, with every chat address pointing back at Butterfly and no key
in it anywhere.

## Machines, and why one isn't answering

Settings > Connection lists every machine Butterfly knows, this one first,
with a dot, what it's running, and -- when it didn't answer -- the specific
reason. The reasons stay apart because they ask different things of you. A
refused connection means the machine is up and Butterfly isn't running
there. A timeout means the machine is off, asleep, wedged, or on a network
this one can't reach, and the diagnosis says whether anything accepted the
connection before the silence. An answer that isn't a Butterfly means
another program holds that port. A name that didn't resolve, a TLS failure,
a refused token and a connection that closed early each say so too. Nothing
in a diagnosis repeats the saved address or a token, because a diagnosis is
exactly the text somebody pastes into a bug report.

Each attempt carries a trace id. The machine on the other end remembers the
last few traces it was asked with, so `butterfly.py status` there can confirm
an attempt really arrived, and Settings > Debug shows the process and its
recent traces here. Retry asks again past the brief discovery cache, one
machine or all of them: you've usually just started the machine you're
asking about, and a cached answer would make the button theatre.

Names, icons and order live in `.machines.json` beside the providers. This
machine gets a row there too, which no provider file could give it. Renaming
a machine in Settings rewrites only that catalog; the provider file with the
address and the token in it isn't opened for writing at all. The catalog
name is also the name the sidebar section carries, while the machine's own
name for itself stays visible beside it.

From a terminal, `butterfly.py status` asks every machine again and prints a
line each. `status --json` gives scripts the same answer as JSON, and the
exit code tells degraded from gone: 1 when Butterfly is up with a machine
that isn't, 2 when nothing answered at all. A Butterfly started before this
command knew about machines still answers health, so status says that much
and names the ceiling instead of failing on a route it never had.

Connection also says what Open in Web does for the endpoint you're on.
Hanabi has no web client, and a configured web address doesn't start one:
it buys links to the backend's own pages, while local chats, machines, keys
and the window itself stay here. The list derives from this endpoint's own
facts, so it can't promise a page the thread menu would then refuse to open.

## The honest ceiling

The configuration and the traffic live in Butterfly, but the client still
speaks the journal protocol through it. Butterfly forwards those bytes; it
doesn't understand asks or cards, and it can't serve a journal backend to a
client that doesn't. HTTP endpoints don't proxy at all, for the auth reason
above.

Federation is one hop, so a studio that itself points at a third machine won't
show you the third machine's models. Name that machine directly in your own
providers folder instead. The service list also caches a remote's discovery for
a few seconds, so a file dropped on the studio takes a moment, or one press of
**Reload services**, to stand in your sidebar.

Quitting Hanabi after `make muse` stops the bridge that run started, while
Butterfly keeps running, because other windows and the next launch are using
it. The Muse section therefore stays in the sidebar with its stored chats, and
sending needs `make muse` to bring the bridge back. A Butterfly you started for
a launch doesn't stop when the window closes either; it's a service, and
`butterfly.py status` is how you ask whether it's still there.

One streamed provider reply runs in the client at a time, wherever the service
lives, and [CHAT_PROVIDERS.md](CHAT_PROVIDERS.md) covers what queues behind it.
Butterfly doesn't change that, and it doesn't poll your model servers: a server
is asked when you send, when you open its model picker, or when the sheet tests
it. Machines aren't polled in the background either. A machine is asked when
discovery runs, when you press Retry or Check machines, and when you run
`status`, so a dot in Settings is as old as the last of those -- the trace
and the latency beside it are that attempt's, not a live feed.

`scripts/butterfly_proof.py` runs the whole arrangement in real windows, with
two Butterfly subprocesses, a studio service in a split beside a local one,
keys neither window ever holds, and the Connect Service sheet from no services
at all to a new sidebar section.
