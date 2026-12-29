#!/usr/bin/env python3
"""Draft release notes from commits. Drafts only: nothing here publishes.

The hand-kept alternative goes stale in exactly the way that matters -- it
misses the versions people actually skipped -- but a script that writes its
own guess into the shipped notes would be worse. Commit subjects are good
raw material and still need an editor: a refactor can outrank a feature, a
fix can wear a feature's verb, and only a person knows which seven lines a
reader would thank them for.

So this tool has no publishing verb at all. ``draft`` reads a commit range
and prints a preview plus a draft file whose status says "draft", which the
app refuses to draw even if somebody copies it into the manifest by mistake.
It also refuses to write anywhere under resources/. A maintainer reviews
the draft, rewrites what needs rewriting, and adds the finished entry to
resources/release-notes.json in their own commit; ``check`` then holds that
manifest to the same shape the app reads. No network, no credentials, no
model: pull requests come from the merge commits in the range, and every
choice the heuristics made is listed in the draft's review block.

    scripts/release_notes.py draft --from <ref> --to HEAD --version 0.3.0 \
        --output /tmp/0.3.0-draft.json
    scripts/release_notes.py preview /tmp/0.3.0-draft.json
    scripts/release_notes.py check
"""

import argparse
import json
import re
import subprocess
import sys
from collections import Counter, defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MANIFEST = ROOT / "resources" / "release-notes.json"
VERSION_RE = re.compile(r"^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$")
DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")
MERGE_PR_RE = re.compile(r"^Merge pull request #(\d+) from \S+/(.+)$")
MAX_HIGHLIGHTS = 7

# A fix usually says so in its first word in this history. "Keep" stays out
# on purpose: half its uses are features ("Keep a run that holds an error
# open") and the review block shows the reviewer every candidate anyway.
FIX_START = (
    "fix", "stop", "never", "restore", "repair", "prevent", "don't",
    "do not", "refuse", "bound", "revert",
)
FIX_ANYWHERE = re.compile(
    r"\b(regression|crash|leak|race|deadlock|hangs?|wedged?|stale copy)\b",
    re.IGNORECASE)
# Upkeep subjects that touch src/ without changing what a reader sees.
UPKEEP = re.compile(
    r"^(derive|file|take the derived|rebaseline|teach .*(gate|check|count)|"
    r"keep the .* headers|let .* take their ids|move .* (into|beside)|split |"
    r"rename .* (to|for)|build hanabi as|name .* for its)\b|"
    r"\bfixture(s)?\b|\bthe render key\b",
    re.IGNORECASE)
LABS_WORDS = re.compile(r"\b(labs?|experiments?|beta)\b", re.IGNORECASE)
# Author strings that name a process rather than a person. Emails never
# leave the git read at all.
NOT_A_PERSON = re.compile(
    r"(_|[0-9a-f]{8,}\b|\b(agent|bot|lane|ci|perf|builder)-?\b|@|\[bot\])",
    re.IGNORECASE)


class ReleaseNotesError(Exception):
    pass


def git(args, root=ROOT):
    done = subprocess.run(["git", *args], cwd=root, capture_output=True,
                          text=True)
    if done.returncode != 0:
        detail = done.stderr.strip().splitlines()
        raise ReleaseNotesError(
            "git %s: %s" % (" ".join(args[:2]),
                            detail[-1] if detail else done.returncode))
    return done.stdout


def version_key(version):
    if not VERSION_RE.match(version or ""):
        raise ReleaseNotesError("%r is not a version like 0.3.0" % version)
    return tuple(int(p) for p in version.split("."))


def vocabulary_hits():
    """The public-name patterns, borrowed rather than restated here."""
    sys.path.insert(0, str(ROOT / "scripts"))
    try:
        import check_vocabulary
        return check_vocabulary.PATTERNS
    except Exception:
        return []


def scrubbed(text, patterns):
    return any(p.search(text) for _, p in patterns)


def read_commits(frm, to, root=ROOT):
    """Every commit in frm..to, oldest first, with files and churn."""
    base = git(["rev-parse", "--verify", frm + "^{commit}"], root).strip()
    head = git(["rev-parse", "--verify", to + "^{commit}"], root).strip()
    if base == head:
        raise ReleaseNotesError("%s and %s are the same commit" % (frm, to))
    raw = git(["log", "--reverse", "--no-renames",
               "--format=\x1e%H\x1f%P\x1f%an\x1f%ad\x1f%s",
               "--date=short", "--numstat", base + ".." + head], root)
    commits = []
    for chunk in raw.split("\x1e"):
        lines = [l for l in chunk.splitlines() if l.strip()]
        if not lines:
            continue
        sha, parents, author, date, subject = lines[0].split("\x1f", 4)
        files, churn, src_churn = [], 0, 0
        for line in lines[1:]:
            parts = line.split("\t")
            if len(parts) != 3:
                continue
            added, removed, path = parts
            n = sum(int(x) for x in (added, removed) if x.isdigit())
            files.append(path)
            churn += n
            if path.startswith("src/") or path.startswith("resources/"):
                src_churn += n
        commits.append({
            "sha": sha, "parents": parents.split(), "author": author,
            "date": date, "subject": subject.strip(), "files": files,
            "churn": churn, "src_churn": src_churn, "pull_request": None,
            "order": len(commits),
        })
    if not commits:
        raise ReleaseNotesError("no commits in %s..%s" % (frm, to))
    return base, head, commits


def attribute_pull_requests(commits, root=ROOT):
    """Tag each commit with the merged pull request that brought it in."""
    by_sha = {c["sha"]: c for c in commits}
    pulls = {}
    for c in commits:
        m = MERGE_PR_RE.match(c["subject"])
        if not m or len(c["parents"]) < 2:
            continue
        number = int(m.group(1))
        patterns = vocabulary_hits()
        pulls[number] = {"number": number,
                         "branch": "" if scrubbed(m.group(2), patterns)
                         else m.group(2),
                         "merge": c["sha"][:8]}
        try:
            brought = git(["rev-list",
                           c["parents"][0] + ".." + c["parents"][1]],
                          root).split()
        except ReleaseNotesError:
            brought = []
        for sha in brought:
            if sha in by_sha and by_sha[sha]["pull_request"] is None:
                by_sha[sha]["pull_request"] = number
    return [pulls[n] for n in sorted(pulls)]


def labs_beta(commit, root=ROOT):
    """A Labs switch arrived or went live in this commit.

    Touching the experiment registry isn't enough -- refactors move it --
    so this reads the added lines for a live case or a Labs settings row,
    and trusts the subject when it says the words outright.
    """
    if LABS_WORDS.search(commit["subject"]):
        return True
    touched = [f for f in commit["files"]
               if f in ("src/ui/experiments.h", "src/ui/settings_catalog.h")]
    if not touched:
        return False
    try:
        diff = git(["show", "--format=", "--unified=0", commit["sha"],
                    "--", *touched], root)
    except ReleaseNotesError:
        return False
    added = [l[1:] for l in diff.splitlines()
             if l.startswith("+") and not l.startswith("+++")]
    return any("Availability::Live" in l or "Pane::Labs" in l for l in added)


def classify(commit, patterns):
    subject = commit["subject"]
    if len(commit["parents"]) > 1:
        return "merge"
    if scrubbed(subject, patterns):
        return "needs-scrubbing"
    if not any(f.startswith(("src/", "resources/")) for f in commit["files"]):
        return "upkeep"
    prefix = re.match(r"^(\w+)(?:\([^)]*\))?!?:\s+", subject)
    if prefix:
        kind = prefix.group(1).lower()
        if kind in ("test", "docs", "chore", "build", "ci", "refactor",
                    "style", "perf"):
            return "upkeep"
        if kind == "fix":
            return "fix"
    if UPKEEP.match(subject):
        return "upkeep"
    if subject.lower().startswith(FIX_START) or FIX_ANYWHERE.search(subject):
        return "fix"
    return "feature"


def contributors(commits, patterns):
    spellings = defaultdict(Counter)
    skipped = Counter()
    for c in commits:
        name = c["author"].strip()
        if not name or NOT_A_PERSON.search(name) or scrubbed(name, patterns):
            skipped[name] += 1
            continue
        spellings[name.lower()][name] += 1
    people = sorted(counter.most_common(1)[0][0]
                    for counter in spellings.values())
    return people, sorted(skipped)


def repository_url(root=ROOT):
    try:
        url = git(["remote", "get-url", "origin"], root).strip()
    except ReleaseNotesError:
        return ""
    m = re.match(r"(?:git@github\.com:|https://github\.com/)(.+?)(?:\.git)?$", url)
    return "https://github.com/" + m.group(1) if m else ""


def make_draft(frm, to, version, date=None, root=ROOT):
    version_key(version)
    if date and not DATE_RE.match(date):
        raise ReleaseNotesError("%r is not a date like 2026-12-29" % date)
    patterns = vocabulary_hits()
    base, head, commits = read_commits(frm, to, root)
    pulls = attribute_pull_requests(commits, root)
    for c in commits:
        c["kind"] = classify(c, patterns)
        c["beta"] = c["kind"] == "feature" and labs_beta(c, root)

    # Highlights: the largest reader-facing feature commits, at most one
    # per pull request so one big change can't take three lines. Churn is
    # a ranking, not a judgment, which is why the candidates it passed
    # over ride along in the review block.
    # A merged pull request already carries a person's judgment that the
    # change is one thing worth naming, so its largest commit outranks a
    # larger unmerged refactor; churn only orders each group.
    features = sorted((c for c in commits if c["kind"] == "feature"),
                      key=lambda c: (c["pull_request"] is None,
                                     -c["src_churn"]))
    chosen, omitted, seen_pulls = [], [], set()
    for c in features:
        pull = c["pull_request"]
        if len(chosen) < MAX_HIGHLIGHTS and (pull is None or pull not in seen_pulls):
            chosen.append(c)
            if pull is not None:
                seen_pulls.add(pull)
        else:
            omitted.append(c)
    chosen.sort(key=lambda c: c["order"])
    fixes = [c for c in commits if c["kind"] == "fix"]
    people, skipped_authors = contributors(commits, patterns)
    repo = repository_url(root)

    def line(c):
        return {"sha": c["sha"][:8], "subject": c["subject"],
                "pull_request": c["pull_request"], "beta": c["beta"],
                "src_churn": c["src_churn"]}

    entry = {
        "version": version,
        "date": date or commits[-1]["date"],
        "status": "draft",
        "highlights": [
            {"text": reader_text(c["subject"]), "beta": c["beta"],
             **({"pull_request": c["pull_request"]} if c["pull_request"] else {})}
            for c in chosen
        ],
        "fixes": len(fixes),
        "contributors": people,
        "source": {
            "from": base[:8], "to": head[:8],
            "pull_requests": [p["number"] for p in pulls],
            **({"compare_url": "%s/compare/%s...%s" % (repo, base[:8], head[:8])}
               if repo else {}),
        },
    }
    entry["review"] = {
        "note": ("A draft from commits, not release notes yet. Rewrite "
                 "the highlights, swap in anything better from the "
                 "candidates below, drop this review block, and add the "
                 "entry to resources/release-notes.json with status "
                 "\"published\" in your own commit. Nothing does that "
                 "step for you."),
        "commits": len(commits),
        "pull_requests": pulls,
        "candidates_not_chosen": [line(c) for c in omitted],
        "fixes_counted": [line(c) for c in fixes],
        # Shas only: the subject carries the name that kept it out, and
        # a draft people paste around shouldn't spread it further.
        "needs_scrubbing": [c["sha"][:8] for c in commits
                            if c["kind"] == "needs-scrubbing"],
        "upkeep_skipped": sum(1 for c in commits if c["kind"] == "upkeep"),
        "authors_not_credited": len(skipped_authors),
    }
    return entry


def reader_text(subject):
    """A commit subject as a reader should meet it."""
    text = re.sub(r"^\w+(?:\([^)]*\))?!?:\s+", "", subject)
    return text[:1].upper() + text[1:] if text else subject


def preview(entry):
    out = ["%s (%s, %s)" % (entry["version"], entry["date"],
                            entry.get("status", "?"))]
    for h in entry.get("highlights", []):
        text = h["text"] + (" (beta)" if h.get("beta") else "")
        if h.get("pull_request"):
            text += "  #%d" % h["pull_request"]
        out.append("  - " + text)
    tail = []
    if entry.get("fixes"):
        tail.append("%d fix%s" % (entry["fixes"], "" if entry["fixes"] == 1 else "es"))
    if entry.get("contributors"):
        tail.append("thanks to " + ", ".join(entry["contributors"]))
    if tail:
        out.append("  " + "; ".join(tail) + ".")
    source = entry.get("source", {})
    if source.get("compare_url"):
        out.append("  All changes: " + source["compare_url"])
    return "\n".join(out)


def check_entry(entry, where, published_only=True):
    errors = []
    try:
        version_key(entry.get("version"))
    except ReleaseNotesError as e:
        errors.append("%s: %s" % (where, e))
    if not DATE_RE.match(entry.get("date") or ""):
        errors.append("%s: date %r isn't YYYY-MM-DD" % (where, entry.get("date")))
    status = entry.get("status")
    if published_only and status != "published":
        errors.append("%s: status %r; the shipped manifest holds published "
                      "entries only, and the app won't draw this one"
                      % (where, status))
    if not published_only and status not in ("draft", "published"):
        errors.append("%s: status %r" % (where, status))
    highlights = entry.get("highlights")
    if not isinstance(highlights, list) or not highlights:
        errors.append("%s: no highlights" % where)
        highlights = []
    if len(highlights) > MAX_HIGHLIGHTS:
        errors.append("%s: %d highlights, more than %d"
                      % (where, len(highlights), MAX_HIGHLIGHTS))
    patterns = vocabulary_hits()
    for i, h in enumerate(highlights):
        text = h.get("text") if isinstance(h, dict) else None
        if not text or not isinstance(text, str):
            errors.append("%s: highlight %d has no text" % (where, i))
            continue
        if h.get("beta") and "(beta)" in text:
            errors.append("%s: highlight %d says (beta) twice; the app adds "
                          "it from the flag" % (where, i))
        if scrubbed(text, patterns):
            errors.append("%s: highlight %d carries a name this public "
                          "project doesn't use" % (where, i))
        pull = h.get("pull_request")
        if pull is not None and not (isinstance(pull, int) and pull > 0):
            errors.append("%s: highlight %d pull_request %r" % (where, i, pull))
    fixes = entry.get("fixes", 0)
    if not isinstance(fixes, int) or fixes < 0:
        errors.append("%s: fixes %r" % (where, fixes))
    for name in entry.get("contributors", []):
        if not isinstance(name, str) or NOT_A_PERSON.search(name) \
                or scrubbed(name, patterns):
            errors.append("%s: contributor %r doesn't read as a person"
                          % (where, name))
    url = (entry.get("source") or {}).get("compare_url", "")
    if url and not url.startswith("https://"):
        errors.append("%s: compare_url isn't https" % where)
    if "review" in entry and published_only:
        errors.append("%s: the draft's review block is still here" % where)
    return errors


def check_manifest(path=MANIFEST):
    try:
        document = json.loads(Path(path).read_text())
    except (OSError, ValueError) as e:
        return ["%s: %s" % (path, e)]
    if document.get("format") != 1:
        return ["%s: format %r, want 1" % (path, document.get("format"))]
    releases = document.get("releases")
    if not isinstance(releases, list):
        return ["%s: releases isn't a list" % path]
    errors, seen = [], set()
    for entry in releases:
        where = "%s %s" % (Path(path).name, entry.get("version", "?"))
        errors += check_entry(entry, where)
        if entry.get("version") in seen:
            errors.append("%s: %s appears twice"
                          % (Path(path).name, entry.get("version")))
        seen.add(entry.get("version"))
    return errors


def cmd_draft(args):
    output = Path(args.output).expanduser()
    resolved = output if output.is_absolute() else Path.cwd() / output
    try:
        resolved.resolve().relative_to((ROOT / "resources").resolve())
        raise ReleaseNotesError(
            "%s is under resources/. A draft doesn't go where the app reads "
            "published notes; write it somewhere you'll review it."
            % args.output)
    except ValueError:
        pass
    if output.exists() and not args.force:
        raise ReleaseNotesError(
            "%s exists; --force replaces it, and your edits with it" % args.output)
    entry = make_draft(args.frm, args.to, args.version, args.date)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(entry, indent=2, ensure_ascii=False) + "\n")
    print(preview(entry))
    review = entry["review"]
    print("\nDraft written to %s: %d commits, %d pull requests, %d "
          "candidates not chosen, %d needing scrubbing. Nothing was "
          "published; the app won't draw a draft."
          % (args.output, review["commits"], len(review["pull_requests"]),
             len(review["candidates_not_chosen"]), len(review["needs_scrubbing"])))
    return 0


def cmd_preview(args):
    entry = json.loads(Path(args.path).read_text())
    errors = check_entry(entry, args.path, published_only=False)
    print(preview(entry))
    for e in errors:
        print("  ! " + e)
    return 1 if errors else 0


def cmd_check(args):
    path = Path(args.path) if args.path else MANIFEST
    errors = check_manifest(path)
    if errors:
        for e in errors:
            print("release_notes: " + e)
        return 1
    releases = json.loads(path.read_text())["releases"]
    print("release_notes: %d published version%s, all readable"
          % (len(releases), "" if len(releases) == 1 else "s"))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    draft = commands.add_parser("draft", help="write a draft from a commit range and print it")
    draft.add_argument("--from", dest="frm", required=True)
    draft.add_argument("--to", default="HEAD")
    draft.add_argument("--version", required=True)
    draft.add_argument("--date")
    draft.add_argument("--output", required=True)
    draft.add_argument("--force", action="store_true")
    draft.set_defaults(run=cmd_draft)
    show = commands.add_parser("preview", help="print a draft as a reader would meet it")
    show.add_argument("path")
    show.set_defaults(run=cmd_preview)
    check = commands.add_parser("check", help="hold the shipped manifest to the app's shape")
    check.add_argument("path", nargs="?")
    check.set_defaults(run=cmd_check)
    args = parser.parse_args(argv)
    try:
        return args.run(args)
    except ReleaseNotesError as e:
        print("release_notes: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
