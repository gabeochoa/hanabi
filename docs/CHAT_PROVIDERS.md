# Chat providers

A chat provider is a model server you name yourself, and its chats are
ordinary Hanabi conversations. They sit in the sidebar under the provider's
own heading, open in real panes with the real transcript and composer, split
beside each other, and come back after a restart. There's no web view in any
of it. Hanabi ships one setup, for Muse, and it's below. Every other provider is
yours to name. [Butterfly](BUTTERFLY.md) holds those services and carries
their traffic now, including services on another of your machines, so the
client never holds a provider's key; an older row in your gitignored
`.settings.json` still works as well.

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

Muse publishes a Gadget SDK, so `make muse` pairs this Mac with Muse as a
community gadget and talks to your own Muse machine directly. There's no
Chrome in the path, and nothing to install first beyond Xcode Command Line
Tools, whose `swiftc` builds two small macOS helpers once:

1. **The first time**, the terminal asks for an SDK token from
   https://gadgets.muse.ai/settings/sdk-tokens. The input is hidden; the
   token isn't logged or put in an argument. Hanabi then advertises a name
   like `MuseGadget1A2B3C` over Bluetooth and prints the phone steps:
   Settings > Devices > Developer mode > Allow community devices > Add
   Device. You approve the Mac in the Muse app, because consent is yours.
2. The paired credentials land in
   `~/Library/Application Support/MuseGadgetPair`, private to you, in the
   same layout other macOS Gadget clients use. If you already paired there,
   Hanabi doesn't ask you to pair again.
3. Hanabi refreshes the device token when needed, opens the Noise-encrypted
   connection to your default Muse machine, imports the main conversation
   with Muse's message ids and times, and finds finished Spaces in it.
4. A small bridge starts on `http://127.0.0.1:18610/v1` and Hanabi launches,
   with the chats standing under **MUSE**. Spaces open locally from
   `http://127.0.0.1:18610/spaces/`, so they don't need a `muse.ai` login.

Every later run skips Bluetooth completely. `make muse-pair` does only the
one-time pairing if you'd rather separate that step.

The bridge registers Hanabi on Muse's control stream, but it doesn't offer a
shell, files or controls: its only command describes itself. A new chat under
MUSE gets its own random `session_id`, and an id Muse has never seen creates
a side chat, as the SDK documents. Follow-ups return to that side chat with
only the new words. An imported web thread tries its UUID first; if Muse
doesn't know that id as a side chat, the bridge carries the local history
into the fresh chat once instead of starting empty. Hanabi tells the bridge
which chat a completion is for through `"send_chat_id": true`, and the app
honors that only on loopback.

The limits are worth stating plainly. The Gadget history route imports the
main conversation, not a sidebar listing of every side chat Muse has ever
had, so old side chats already in Hanabi stay and keep working, but this
route won't discover a side chat created only on the phone. It pages forward
with `after_seq` while Muse says there's more; if Muse gives the newest
window first, messages older than that window aren't something the route can
ask for. Attachments, generated images and approval cards don't come across
as themselves yet. Quitting Hanabi stops the bridge that run started, while
Butterfly keeps running with the Muse section still in the sidebar, so plain `make run`
shows the stored chats and sending needs the bridge that `make muse` starts.

`make muse-web` keeps the older dedicated-Chrome route as a fallback. It can
still import up to 30 chats from the sidebar it sees, then it types into the
real page and reads the rendered reply. Your everyday Chrome isn't touched,
but that route naturally breaks sooner when the site changes.

Noise, pairing v5, the wire framing and reply tracking are adapted from the
Apache-2.0 [muse-gadget-sdk](https://github.com/meta/muse-gadget-sdk) and the
Apache-2.0 [muse-client](https://github.com/wong2/muse-client), whose
CoreBluetooth helper solved pairing on a Mac. History widgets and Space
bundles follow [r1-muse](https://github.com/datasurfer82/r1-muse). Attribution
and licenses are in `scripts/muse_gadget/NOTICE`. Python's standard library
does the protocol work; CryptoKit supplies X25519, P-256 and AES-GCM, so
there's no pip or npm step. `scripts/muse_gadget_proof.py` runs token
rotation, Noise, history, side chats, Spaces and Hanabi's own composer
against a reference machine, since nobody should run a proof against their
real account.

## Naming one

Settings > Connection > **Connect Service…** is the shortest route: pick
"OpenAI-compatible or local server", test the address, and Save puts the new
section in the sidebar without a relaunch. Writing the provider file yourself
is just as supported, and [BUTTERFLY.md](BUTTERFLY.md) has that schema beside
Muse, journal backends and a Butterfly on another machine.

What follows is the older settings row. Butterfly folds it in when the file is
there, and a launch without Butterfly reads it directly, so it hasn't stopped
meaning anything:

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

`kind` can stay out of a settings row, since this is the only kind it names.
`model` can too when `models` is there, and the first entry is the default.
An address the client dials itself has to be https, or http on this Mac or
your Tailscale network, and it can't carry credentials, a query or a
fragment. A provider file doesn't have the network restriction, because
Butterfly does the dialling and the client only sees Butterfly. Up to 32
providers fit in the file, each with its own section.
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
above. Through Butterfly, which is how the ordinary launches run, Butterfly
reads it at request time from its own environment and injects it on the way
to the server, so the client never holds the key at all; a key file works
there too. A direct launch reads the variable itself. Either way, the key
isn't written to the settings file by any script here, it doesn't go in the
chat store, the layout, a log line or an error message, and a server that
echoes a refused key back in its error sentence gets that sentence shown
with the key taken out.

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
one. Removing a provider, from the providers folder or `.settings.json`, doesn't
touch its store. A tab you left open says the provider isn't in the file any more, and putting the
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
