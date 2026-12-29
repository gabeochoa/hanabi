# Prompt links

A prompt link opens a draft somebody else wrote, so you can read it before
anything happens. It's meant for the comment on a change that says "ask it
about this" — the link fills a composer, and sending stays your call.

## The shapes

```
hanabi://new?prompt=Review+the+water+shader&model=claude-opus-5&change=D123456789
hanabi://thread/<thread-id>?prompt=One+more+pass
```

The scheme is the one the bundle already registers, so a build with its own
name uses its own scheme. `prompt` is the only required parameter. Query
values use ordinary URL encoding: `+` is a space, `%2B` is a plus, and
decoding happens exactly once.

- **`model`** stages a model for a new conversation's draft alone. It
  doesn't move your standing default, and it isn't applied to a thread
  that already exists — the composer says so when a link tried.
- **`change`** stands as a visible `Change: D123456789` line at the top of
  the draft. Deleting the line really removes it, and Hanabi doesn't fetch
  anything about the change because a link named it.

There's no repository or project parameter yet. Projects aren't something
Hanabi can aim a draft at today, so a link that names one refuses whole
rather than quietly dropping the part that mattered.

## What a link can't do

No parameter sends a message, runs a command, installs anything, or changes
a permission, whatever spelling or encoding it arrives in. Unknown and
repeated parameters refuse the link, a draft that opens with `/` is prose
rather than a command, and the words only reach a backend when you press
Send.

Invisible and direction-changing characters come out before the draft is
shown, and the composer says how many there were, so what you review is
exactly what a send would carry. Ordinary non-Latin text isn't touched.
A new conversation always gets a fresh tab; a thread whose composer already
holds words or files asks before anything gets replaced, showing both
drafts. Escape keeps yours.

Prompts cap at 8,000 characters. Past that the link refuses whole, because
a truncated prompt could be missing the sentence that changed its meaning.

The boundary behind this is in [SECURITY.md](SECURITY.md).
