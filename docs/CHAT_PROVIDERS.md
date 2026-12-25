# Chat providers

A chat provider is a model server you name yourself, and its chats are
ordinary Hanabi conversations. They sit in the sidebar under the provider's
own heading, open in real panes with the real transcript and composer, split
beside each other, and come back after a restart. There's no web view in any
of it. Hanabi ships one setup, for Muse, and it's below. Every other provider is
yours to name, and the address you configure lives in your gitignored
`.settings.json`.

The server has to speak the widely used OpenAI-shaped chat completions API,
the one local model servers and many hosted ones publish. Hanabi sends a
`POST` to `{base_url}/chat/completions` with the model, the conversation so
far and `stream: true`, and reads the reply as it streams back. A server that
answers with one JSON document instead still works. It asks
`GET {base_url}/models` when you open the model picker, and falls back to the
models you wrote in the file when the server doesn't answer.

## Muse, in one command

```bash
make muse
```

Muse (https://muse.ai) publishes no chat API, so there's no server to
point a row at. `make muse` builds the missing piece on your own Mac instead,
and there's nothing to set first:

1. **The first time**, a Chrome window opens on muse.ai and the terminal
   waits while you sign in. That's Hanabi's own Chrome profile,
   `~/.config/hanabi/muse-profile`, so your everyday Chrome and the sign-ins
   in it aren't touched, read or copied. Signing in is the one step nobody
   should automate, so it's yours.
2. Hanabi imports the chats already in Muse's sidebar -- the main chat and up
   to 30 side chats -- into the same provider store every other chat lives in.
3. A small bridge starts on `http://127.0.0.1:18610/v1` (or an already-healthy
   one is reused), and `.settings.json`'s muse row is pointed at it.
4. Hanabi launches, with those chats standing under **MUSE** in the sidebar.
   When you quit, the bridge and the Chrome this run started stop with it.

Every run after the first opens that profile headless, because it stayed
signed in, so you won't see a window at all. If the session has expired, the
visible window comes back on its own and the terminal says why.

The bridge is what makes the chats native rather than a page in a frame. To
Hanabi it's an ordinary completions server. Behind that it drives your
signed-in Muse tab over the Chrome DevTools Protocol -- typing into the real
composer, pressing Enter, and reading the rendered reply back as it arrives --
so Muse's own page performs its own sign-in and encryption, and no cookie,
token or password ever leaves it. There's no stealth in it either: Chrome runs
as Chrome, with its ordinary flags and a debugging port on loopback, because
this is you using your own account from your own computer. The bridge listens
only on loopback, refuses any request carrying a web page's `Origin`, and
never logs a prompt or a reply.

A new chat under MUSE becomes a new side chat on muse.ai, and a follow-up
returns to the thread it belongs to, imported chats included. Hanabi tells the
bridge which chat a completion is for through `"send_chat_id": true` on the
row, and the app honors that only for a loopback address, so no hosted server
ever learns how you file your chats locally. A fork, or a chat from before the
bridge existed, carries its history into a fresh side chat in plain words once
and is known from then on.

The honest limits are worth stating plainly. Chrome has to stay running --
headless, in the background -- for as long as you want Muse to answer, and
`make muse` is what arranges that; plain `make run` shows your Muse chats but
can't send to them until a bridge is up. Replies arrive as the words the page
renders, so attachments, generated images and approval cards don't come across
as themselves; when Muse wants an approval, the reply says so and you answer it
in the Chrome window. If you leave an unsent draft in that window, the bridge
won't type over it and tells you instead. The import reads the sidebar Muse
shows, so a chat that isn't in that sidebar, or one beyond the first 30, won't
appear until it is. And because the bridge reads a live page rather than a
published API, a redesign of muse.ai can break it until the selectors in
`scripts/muse_bridge.py` catch up -- it uses the site's own data attributes to
give them the best chance of surviving.

Those selectors, and the rule that only text which has stopped changing goes
into an append-only stream, follow the MIT-licensed
[Muse-Chat-MCP](https://github.com/duclm1x1/Muse-Chat-MCP) project. Hanabi's
bridge is its own implementation in Python's standard library, so `make muse`
doesn't need Node, npm or a downloaded browser. `scripts/muse_bridge_proof.py`
runs the whole loop -- real Chrome, real bridge, Hanabi's own composer --
against a fixture site, since nobody should run a proof against their real
account.

## Naming one

```json
"chat_providers": [
  {
    "id": "muse",
    "name": "Muse",
    "kind": "openai_compat",
    "base_url": "http://127.0.0.1:8000/v1",
    "api_key_env": "MUSE_API_KEY",
    "model": "muse-spark",
    "models": ["muse-spark"]
  }
]
```

That's a server running on this Mac. A hosted one looks the same, with an
https address and whatever model ids that host publishes:

```json
{
  "id": "hosted",
  "name": "Hosted models",
  "base_url": "https://models.example.com/v1",
  "api_key_env": "HOSTED_API_KEY",
  "models": ["big-one", "fast-one"]
}
```

`kind` can stay out, since there's only one kind. `model` can too when
`models` is there, and the first entry is the default. The base address has
to be https, or http on this Mac, and it can't carry credentials, a query or
a fragment. Up to 32 providers fit in the file, each with its own section.
A row that doesn't make sense drops on its own and says why, without
repeating what you wrote, and your backend and your other providers keep
working. A provider on its own is a whole settings file, so a fresh clone
keeps its sample data and gains the section beside it.

`scripts/open_chat_provider.py` writes a row like the first one above if it
isn't there, with `MUSE_BASE_URL` naming a different server and `MUSE_MODEL` a
different model. `make muse` runs it with `--local-bridge` instead, and that
mode owns the address outright -- a row left over from an older setup shouldn't
turn a one-command launch into a chat that can't answer. The name and model you
picked, your web panels, your endpoints and your look all stay exactly as they
were.

## Your key

Put the key in the environment variable the row names, as `api_key_env` does
above. Hanabi reads it at request time and sends it as a bearer token to that
provider's server. The key isn't written to the settings file by any script
here, it doesn't go in the chat store, the layout, a log line or an error
message, and a server that echoes a refused key back in its error sentence
gets that sentence shown with the key taken out.

An `api_key` field in the local file also works, for a key that only means
anything to a server on this Mac. The two spellings can't appear together,
because a row that names two keys hasn't said which one it means. A hosted
key belongs in the environment, since `.settings.json` is a file people copy
between machines.

## Chatting

Each provider's section stands under Multiplexes, above Saved views, with
its rows scrolling inside the same cap a web panel uses. A long history
doesn't push the rest of the sidebar off the window, and folding a section
keeps its heading and `+` in place. A search hides the band, so matched
chats return among the results instead. The `+` on the section heading
starts a chat, and an empty provider keeps its heading on Home so there's
always somewhere to press it. The first prompt
names the chat. Option-click any chat row, provider or backend, to open it in
a split beside what you're reading, and two provider chats answer side by
side the way any two conversations do.

Rename, fork, pin, archive, search, tabs, drafts and Multiplex all work the
way they work everywhere else. Delete chat is in the row and tab menus, and
it closes the chat's tabs and removes its store record, draft and held
retries together. The model chip in the composer shows the chat's own model,
and its picker lists what the server serves. Picking one stores it on that
chat, so two chats with one provider can run different models.

## Where the chats live, and what leaves this Mac

Chats live as JSON under `chat-providers/<provider>/` beside Hanabi's
`settings.json`, which on a Mac is in `~/Library/Application Support/`. One
file holds one chat: its title, model, times and messages. Writes are atomic,
so a crash mid-reply costs at most the last couple of seconds of that reply.
The store sits outside every backend's cache, so switching backends keeps
your provider chats and their open tabs. `HANABI_CHAT_PROVIDER_DIR` puts the
store somewhere else, which the tests use.

When you send a message, that provider's server gets the chat's whole
history and the new prompt, because the completions API doesn't hold a
conversation for you. When you open the model picker, it gets asked what it
serves. That's the whole list. Hanabi doesn't talk to the provider at launch,
on a poll, or when a transcript renders, so restoring a layout full of
provider chats makes no requests at all.

Your backend hears nothing about any of this. Provider ids never reach it:
not in a catalog read, a pin or folder write, a link preview, a subscription,
or a search. Links in a provider transcript only go anywhere when you click
one. Removing a provider from `.settings.json` doesn't touch its store. A tab
you left open says the provider isn't in the file any more, and putting the
row back brings the chat back where it was.

## When a reply doesn't arrive

Stop keeps what arrived. The reply settles as a finished turn with the words
you watched stream in, and Stop works even while a silent server hasn't sent
a byte.

A server that answers and refuses, with a status, an error in the stream, or
an empty reply, gives your words back. The turn comes out of the store, the
draft returns to the composer, and the notice carries the server's own
sentence with a Retry beside it.

A server that doesn't answer at all is different, because nothing knows
whether it heard you. Your message stays in the chat and in Hanabi's outbox,
and the outbox retries it on its own clock. That notice says the message is
held rather than naming the transport failure, which is a real limit of this
version. The retry finds its original turn by the send's own id, so it never
writes your prompt twice, and a turn that finished before a crash could
confirm it settles from the store instead of asking the server to say it
again. Words that arrived before a connection died stay in the transcript,
with a notice saying the reply was cut short.

## The honest ceiling

One reply streams in this client at a time. That slot doesn't hold the rest
of the app hostage, though: a backend with its own queue gets your input
immediately while a provider turn runs, files included, and starts or queues
the run itself. A provider has no queue to offer, so a second provider send
stands as a visible card in this Mac's queue and goes when the stream lets
go. Attachments don't work yet for provider chats, and the composer says so rather
than accepting a file it can't send. There's no steering, no Spaces or
folders, no artifacts, no compaction and no live events for these chats,
because the completions API and a folder of JSON files don't have them. The
menus and the composer strip simply don't offer them.

A picker shows 14 models at most, with the chat's own model always among
them. A server serving hundreds needs its `models` list narrowed in
`.settings.json` to the ones you actually pick. Reasoning a server streams
beside the reply shows as thinking rather than as words, and a provider
section doesn't appear during a search that matches nothing in it.

If what you want is a service's own pages instead, with its sign-in and
features intact, that's a [web panel](WEB_PANELS.md). A provider is for a
server that speaks this API -- one that publishes it, or the Muse bridge
running on your Mac -- and in exchange its chats get Hanabi's transcript,
composer, search and layout.
