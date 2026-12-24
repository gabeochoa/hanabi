# The reference plugin store

A complete Hanabi store in the Python standard library, with two plugins and
no dependencies. Copy it when you want a store of your own, or run it as it
stands to develop a plugin against the real app.

```bash
python3 tools/reference_store/server.py --port 8791
```

Then add `http://127.0.0.1:8791` in Hanabi under **Settings → Store**. For a
single launch instead:

```bash
HANABI_STORE_URLS=http://127.0.0.1:8791 ./output/hanabi.exe
```

Thread Notes is the sample to read first. It follows the current thread,
matches the theme, keeps a note per thread in the host's private storage, and
can put that note in the composer without sending it. Focus Clock is smaller
still, and exists partly so catalog search has something to narrow.

The catalog lives in `catalog.json`; each plugin is a static directory under
`plugins/`. Install records go to `.state.json` beside the server, so
restarting it doesn't forget what a client installed. `--state ''` keeps them
in memory instead, and `--token` requires one bearer token for install
records. Without a token, a bearer token a client does send still separates
its account from everyone else's.

[`docs/STORE_API.md`](../../docs/STORE_API.md) describes the routes and the
rules a store has to keep. [`docs/PLUGIN_API.md`](../../docs/PLUGIN_API.md)
describes what a plugin page can ask Hanabi for.
