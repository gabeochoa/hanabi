# Web panels

A web panel is a page you name yourself, open beside your conversations, and
sign in to once. Your mail, a dashboard, a link somebody shared with you.
Hanabi ships no panels and knows no addresses. The address lives in your
gitignored `.settings.json`, and that's the only place it lives.

A panel isn't a plugin, and the difference matters. A plugin is somebody
else's page running under a consent screen, so it gets no cookies, no
redirects off its own origin, and a bridge that checks every call. A panel is
your own browser window. It keeps its login, follows a sign-in wherever the
sign-in sends it, and gets no bridge at all. Nothing is injected into it,
nothing evaluates a script in it, and it can't see a thread, a theme, or a
credential.

## Naming one

```json
"web_panels": [
  {
    "id": "notes",
    "name": "Notes",
    "url": "https://notes.example.com/spaces/abc",
    "placement": "panel",
    "width": 920
  }
]
```

Paste the link you actually want, however deep it goes. A query and a fragment
both survive, because they're often the link. `width` is optional and runs
from 480 to 1400 points. The address has to be https, or http on this Mac, and
it can't carry credentials in it. A row that doesn't make sense drops on its
own and says why, without repeating what you wrote; your backend and your
other panels keep working.

A panel on its own is a whole settings file. You don't have to describe a
backend before you can open a page, so a fresh clone keeps its sample data.

## Opening one

View > Toggle Web Panel does it, and the palette lists the same command by
name. Hanabi remembers the panel you left open, by id only, so the next launch
gives it back to you. `HANABI_WEB_PANEL=<id>` opens one outright and `off`
opens none.

For a one-word target, put a personal alias in the gitignored
`.makefile.local`. `scripts/open_web_panel.py` adds the row if it isn't there
and leaves an existing row exactly as it is, so a deeper link you pasted by
hand survives:

```make
notes:
	@/usr/bin/python3 scripts/open_web_panel.py --id notes --name Notes --url https://notes.example.com/ --width 920
	@HANABI_WEB_PANEL=notes $(MAKE) run
```

## How it behaves

The panel is wide on purpose, because a signed-in page carries its own list
beside its own content. When the window can hold the panel and a readable
conversation, they stand side by side. When it can't, the panel covers the
workspace instead of vanishing, and the sidebar stays where it was. The plugin
panel stands down while a web panel is open. A palette or a sheet hides the
page, since a web view always draws above the Metal in its rect, and Hanabi
takes the keyboard back as it hides it.

The header carries back, forward, reload, Home, and a close button. Home
returns to the address in your file, which is what you want after a sign-in
strands you somewhere odd. There's no address bar, on purpose. Nothing Hanabi
prints about a panel goes past the host and the path, because a sign-in
callback puts its code in the query.

Popups open as real windows with their opener intact, so a sign-in that
expects one works. Files go up through the ordinary open panel and downloads
land in Downloads, with the page naming the file but never the path. Anything
that isn't http or https is refused, so a page can't hand Hanabi a file or
another app's address.

Each panel id gets its own website data store, derived from the id rather than
stored anywhere. Repointing a panel at another page doesn't hand that page the
first one's cookies. The dev binary and the packaged app keep separate stores,
as macOS sees them as separate programs, so you'll sign in once in each. A
panel costs what a browser tab costs, a few hundred megabytes for a busy page,
and the processes go away when you close it.

## What isn't here

One panel opens at a time, and the toggle picks the first one in the file.
Several panels and a picker for them is a later question, and a toggle that
cycled would make closing one mean opening another. There's no drag handle on
the divider yet; the width is in the file. Hanabi's menu chords still win while
the page has the keyboard, so Cmd-K stays the palette. And there's no way to
clear a panel's site data from inside the app. Quitting and deleting that
panel's folder under `~/Library/WebKit/` does it.

Session expiry isn't Hanabi's to control either. When a login lapses, you'll
sign in again in the panel, the way you would in a browser.
