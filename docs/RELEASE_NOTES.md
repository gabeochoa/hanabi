# Release notes

Hanabi carries its notes in `resources/release-notes.json`, which packaging
copies into the bundle's Resources. That placement is the feature: when an
install replaces the bundle, the running copy reads the new build's notes
before offering the restart, so the update pill can name the version and its
sheet can list the offered version plus every published version the reader
skipped. Settings → About reads the same file. There's no server, no
download, and no changelog page to keep in step.

## A draft is never published for you

`scripts/release_notes.py` drafts an entry from a commit range:

```bash
scripts/release_notes.py draft --from <last-release-ref> --to HEAD \
    --version 0.3.0 --output /tmp/0.3.0-draft.json
scripts/release_notes.py preview /tmp/0.3.0-draft.json
```

The draft takes its highlights from the largest reader-facing feature
commits, one per merged pull request first, marks a change that brought a
Labs switch live as beta, counts the fixes, and credits contributors by name
without ever emitting an email address. Commit subjects carrying a name this
public project doesn't use stay out, listed by hash only. Everything the
heuristics passed over rides along in a review block, because churn is a
ranking and not a judgment: a refactor can outrank the feature people would
thank you for.

Nothing publishes that draft. The tool has no publishing verb, it refuses to
write anywhere under `resources/`, and the app ignores any entry whose status
isn't `"published"`, so a draft copied into the manifest by mistake still
can't become an announcement. Publishing is a maintainer's edit: rewrite the
highlights, swap in anything better from the candidates, drop the review
block, set the status, and add the entry to the manifest in the release
commit. `scripts/release_notes.py check` holds the result to the shape the
app reads, and source checks run it with its tests.

## What the sheet says when notes aren't there

A rebuild of the same version, or a release whose draft nobody reviewed yet,
still earns the pill — an update really is on disk. The sheet then says no
published notes cover it, rather than guessing. The honest ceiling is wider
than that: Hanabi has no tags, no verified update channel, and no downloader,
so "offered" means whatever replaced the bundle, and the version in the
notes is only as true as the `src/version.h` bump that shipped with it. Bump
the version and publish the notes in the same commit, or the pill can't tell
the builds apart.
