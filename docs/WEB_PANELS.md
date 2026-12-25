# Web panels

A web panel is a service you name yourself, opened as ordinary tabs beside
your conversations, and signed in to once. Your mail, a dashboard, another
assistant you keep open all day. Hanabi ships no panels and knows no
addresses. The address lives in your gitignored `.settings.json`, and that's
the only place it lives.

Everything here is a panel, and a page isn't an exception. A page tab drags,
splits, stacks, pins, closes, reopens and restores the way a conversation
does, and it can sit in a Multiplex cell. You can have several pages from one
service open at once, and several copies of the same page.

A page isn't a plugin, and the difference matters. A plugin is somebody
else's page running under a consent screen, so it gets no cookies, no
redirects off its own origin, and a bridge that checks every call. A page is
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
    "url": "https://notes.example.com/",
    "placement": "panel",
    "width": 920,
    "links": [
      { "id": "home", "name": "Home", "path": "/" },
      { "id": "new-chat", "name": "New chat", "path": "/thread/new" },
      { "id": "spaces", "name": "Spaces", "path": "/spaces" },
      { "id": "artifacts", "name": "Artifacts", "path": "/library/artifacts" }
    ]
  }
]
```

Each link is a sidebar row under the panel's own section, in the file's order,
and a panel with no links gets one row for itself. A link's `path` is an
absolute route on the panel's own address: it starts with one slash, and it
can't carry another host, a query or a fragment. The panel's `url` has no such
limit, so paste the link you actually want there, however deep it goes. A
query and a fragment both survive, because they're often the link.

The address has to be https, or http on this Mac, and it can't carry
credentials in it. `placement` and `width` are still accepted so a file written
for the old drawer keeps opening, but the layout decides how wide a pane is
now. A row that doesn't make sense drops on its own and says why, without
repeating what you wrote; a bad link drops its panel the same way, and your
backend and your other panels keep working.

A panel on its own is a whole settings file. You don't have to describe a
backend before you can open a page, so a fresh clone keeps its sample data.

## Opening several things

The sidebar sections sit under MULTIPLEXES and any native chat providers,
and they behave like the rest of the band: they aren't on the folded rail,
and a live search hides them. A panel that shares an id with a chat provider
gives that heading to the native chats, since one service configured twice
shouldn't draw twice. Tabs already open still resolve by id and keep
working. A click opens that
page as a tab, or finds the tab that already holds it wherever that tab lives.
Option-click opens another copy in a split, so the page you're reading doesn't
move to make room for the new one.

The navigation row's **Open another** button does the same thing for the page
you're actually on. Follow a thread from a list in the panel, press it, and
the same thread opens in a pane beside it, so you can send the first pane
back to the list and pick another thread while the copy stays put.
If a sign-in has carried the view to another origin, the copy opens the page
the tab was configured for rather than following it there. A surface tab's
right-click menu also carries Open in split and Convert to Multiplex, in the
same words a conversation gets.

View > Open Web Panel opens or finds the first configured panel, at its first
link when it has links, and the palette lists the same command. It keeps the
shortcut id the old toggle shipped with, so a chord you recorded still means
this. `HANABI_WEB_PANEL=<id>` opens or focuses that panel at launch. `off`
opens and focuses nothing, and it closes nothing either, since a page in your
layout is your work.

For a one-word target, put a personal alias in the gitignored
`.makefile.local`. `scripts/open_web_panel.py` adds the row if it isn't there.
A row that's already there keeps its address, its name and the links it has,
and gains only the link ids it doesn't have yet, so a deeper link you pasted by
hand survives a target that learned about new pages:

```make
notes:
	@/usr/bin/python3 scripts/open_web_panel.py --id notes --name Notes --url https://notes.example.com/ --width 920 --link home Home / --link spaces Spaces /spaces
	@HANABI_WEB_PANEL=notes $(MAKE) run
```

## How it behaves

The layout document is the persistence. It stores the panel id, the link id if
there is one, which copy this is, and a same-origin path when you copied a page
you'd navigated to. It never stores an address, a query or a fragment, so a
layout file isn't somewhere a shared link or a sign-in code can leak from.
The panel the old drawer remembered migrates once: if the layout holds no Browser tab
yet, the panel you left open becomes one, and then the old setting is cleared
so closing that tab sticks.

A tab whose panel or link left the local file stays in the layout and says so
in its pane, the way a Space that left your list does. Put the row back in
`.settings.json` and the page comes back where it was. Switching backends
keeps your pages on purpose, splits and cells included, because they aren't
the backend you just left.

The navigation row carries back, forward, reload, Home and Open another. The
tab strip above it already has the title and the close button, so the row
doesn't repeat either. Home returns to the page that tab opened, which is what
you want after a sign-in strands you somewhere odd. There's no address bar, on
purpose. Nothing Hanabi prints about a panel goes past the host and the path,
because a sign-in callback puts its code in the query.

Background tabs, unselected Multiplex cells and pages in a window this client
doesn't draw yet stay mounted at zero size. Switching tabs doesn't reload a
page, and its scroll and whatever you'd typed into it are still there. The
budget is one web view per open Browser tab, with no hidden cap that silently
reloads tabs past it. That means a layout full of busy pages costs what a
browser full of busy tabs costs, a few hundred megabytes for a heavy one, and
closing a tab is what gives its processes back. A closed tab doesn't stay
mounted, so reopening one reloads it.

Sheets hide the pages, and so do drawn menus, the Multiplex grid picker,
composer popovers, search suggestions and the floating boards, since a web
view always draws above the Metal in its rect whatever layer the drawn thing
asked for. The pages stay loaded behind them, and Hanabi takes the keyboard
back as it hides them. A native menu doesn't hide anything, because AppKit
puts that above every subview already.

A toast doesn't hide a page. It takes the nearest room no native view holds,
which is usually the conversation beside a page, the sidebar when pages hold
the workspace, or the band of strips above them. It doesn't shrink its message
into a narrower gap, because a notice you can't finish reading isn't visible in
any sense that matters. A held notice in a window where it fits nowhere clear
keeps its ordinary place instead, and Hanabi gives up only the views under it
until you copy or dismiss it. The pages come back loaded. That trade is
deliberate: the notice exists because your words couldn't be sent.

Clicking into a page moves Hanabi's pane focus to that pane, mini cells
included, so the ring, splits and Cmd+W all mean the page you just clicked.
The page keeps your keyboard. Hanabi only learns which pane the press landed
in, and its menu chords still win while the page has the keyboard, so Cmd+K
stays the palette.

Popups open as real windows with their opener intact, so a sign-in that expects
one works. Files go up through the ordinary open panel and downloads land in
Downloads, with the page naming the file but never the path. The small apps a
service fetches and renders in a frame work too, since the content a page
makes for itself isn't a file or another app's address; those stay refused,
along with a top-frame data document.

Each panel id gets its own website data store, derived from the id rather than
stored anywhere, and every tab of that panel shares it. Sign in once and Home,
New chat, Spaces and Artifacts are all signed in. Two panels don't share a
store, and the dev binary and the packaged app keep separate ones, as macOS
sees them as separate programs, so you'll sign in once in each.

## The honest ceiling

These are the service's own pages in Hanabi's panes. They aren't a native
client for it, and the distinction decides what you should expect.

A service you point this at may have no public API at all, and no supported
way for a third-party app to read your chats. Hanabi doesn't work around that.
It doesn't speak a private protocol its own clients use, inject JavaScript to
read the page, or touch your cookies and tokens. You sign in to the service
itself, in the panel, and the service decides what the page shows.

So there's no native transcript or composer here, and no list of that
service's chats in Hanabi's sidebar. Its chats aren't in Hanabi's search, its
threads don't get Hanabi's notifications or unread marks, and a page's title is
the panel and link you configured rather than the thread you're reading. What
you do get is the real thing, with its own sign-in checkpoints, rendering and
features intact, in as many panes as you want. If a service publishes an API,
an endpoint row in the same local file is where a native client belongs; the
[server API](SERVER_API.md) describes what that takes. A model server that
speaks the OpenAI-shaped completions API doesn't need that work at all: a
[chat provider](CHAT_PROVIDERS.md) row gives it native chats in the sidebar,
with no web view anywhere.

## What isn't here

There's no way to clear a panel's site data from inside the app. Quitting and
deleting that panel's folder under `~/Library/WebKit/` does it.

Session expiry isn't Hanabi's to control. When a login lapses, you'll sign in
again in the panel, the way you would in a browser.
