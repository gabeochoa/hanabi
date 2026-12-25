# Chat providers

A chat provider is a model server you name yourself, and its chats are
ordinary Hanabi conversations. They sit in the sidebar under the provider's
own heading, open in real panes with the real transcript and composer, split
beside each other, and come back after a restart. There's no web view in any
of it. Hanabi ships no providers and knows no addresses, and the address you
configure lives in your gitignored `.settings.json`.

The server has to speak the widely used OpenAI-shaped chat completions API,
the one local model servers and many hosted ones publish. Hanabi sends a
`POST` to `{base_url}/chat/completions` with the model, the conversation so
far and `stream: true`, and reads the reply as it streams back. A server that
answers with one JSON document instead still works. It asks
`GET {base_url}/models` when you open the model picker, and falls back to the
models you wrote in the file when the server doesn't answer.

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

`make muse` writes the first row above if it isn't there. `MUSE_BASE_URL`
names a different server and `MUSE_MODEL` a different model. A row already in
the file keeps every value it has, and your web panels stay exactly as they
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

The `+` on the section heading starts a chat, and an empty provider keeps its
heading on Home so there's always somewhere to press it. The first prompt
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

One reply streams at a time across the whole app. Several panes can hold
several chats, and a second send for a busy chat waits in this Mac's queue
and goes when the current turn ends, but the stream slot itself is shared
with the backend. Attachments don't work yet, and the composer says so rather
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
server that publishes this API, and in exchange its chats get Hanabi's
transcript, composer, search and layout.
