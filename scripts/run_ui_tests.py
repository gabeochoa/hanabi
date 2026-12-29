#!/usr/bin/env python3
"""Run every scripted UI test (tests/ui/*.e2e), several at a time.

Each script drives the REAL app through output/hanabi_uitest.exe:
synthetic mouse and keyboard into the actual widget tree, assertions
against the text that actually rendered. One process per script, still,
so a hang or a crash is attributed to the script that caused it and
cannot poison the next one. What changed is only how many of those
processes the machine is asked to run at once, and how much machinery
sits between them.

The bash runner this replaces spent most of the suite outside the app.
Measured on the laptop (docs/perf/TEST_SPEED.md), 663 scripts took 539 s,
of which 164 s was the test binary and 373 s was the gaps between
scripts. The gap was process startup repeated: a Python supervisor
per script, then classify_record.py five more times to read five
fields out of one JSON record, plus sed, xargs, shasum and date around
them. This runner imports the same supervisor and the same classifier
and calls them directly, which keeps every ownership rule they encode
-- a child in its own session, signals only to its group, one wait,
a census afterwards, a verdict taken from the validated record rather
than an exit code -- without paying six interpreter startups to reach
them.

ISOLATION is unchanged, because it never depended on the runner being
serial. Every script gets its OWN home directory, its own cache dir,
its own token file and its own private pasteboard, all inside one temp
root that's removed at the end. The user's real settings.json is never
read or written, the mock backend is forced, and no script can see a
file another script wrote. One process per script, one directory per
script: order and overlap alike can't change a verdict.
HANABI_UI_KEEP_HOMES=1 keeps the directories for inspection
(scripts/harness_gate.sh reads them back).

Windowed scripts are the exception to overlap. They open a real
window and post real input into it, so two at once would fight over
focus and neither verdict would mean anything. They're run one at a
time, with nothing else running alongside them. Headless scripts have
no window and no shared surface, and their latency assertions count
frames rather than wall clock, so they fill the machine.

HANABI_UI_JOBS sets the headless concurrency. The default is the
physical core count, capped so a large machine doesn't launch more
Metal contexts than the work can use.

EXIT: non-zero if any script failed or timed out.
"""

import concurrent.futures
import hashlib
import json
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT = SCRIPT_DIR.parent
sys.path.insert(0, str(SCRIPT_DIR / "lib"))
import classify_record  # noqa: E402
import supervise as supervisor  # noqa: E402

POLICY_KEYS = (
    "HANABI_UI_POLICY", "HANABI_E2E_HEADLESS_ONLY", "HANABI_UI_EXE",
    "HANABI_UI_TESTS",
)


def is_armed(value):
    return bool(value) and value != "0"


def sha256_of(path):
    try:
        return hashlib.sha256(Path(path).read_bytes()).hexdigest()
    except OSError:
        return "unknown"


def json_str(value):
    return str(value).replace("\\", "\\\\").replace('"', '\\"')


def default_jobs():
    # Physical cores where the OS will say so. The test binary is
    # single-threaded apart from its loader, so one script per core is
    # the natural width; more than that mostly buys context switches
    # and GPU queueing.
    cores = None
    if sys.platform == "darwin":
        try:
            out = subprocess.run(
                ["sysctl", "-n", "hw.physicalcpu"], capture_output=True,
                text=True, timeout=5)
            cores = int(out.stdout.strip())
        except (OSError, ValueError, subprocess.SubprocessError):
            cores = None
    if not cores:
        cores = os.cpu_count() or 4
    return max(1, min(cores, 8))


def parse_fixture(text):
    """The script's declared '# env:' line and '# settings:' line.

    Returns (declared_env, fixture_keys, refuse_reason, settings).
    The refusals are the policy tests' whole subject: a fixture may
    not move the launch boundary from inside itself, and an ambiguous
    declaration is refused rather than resolved by hoping.
    """
    env_lines = re.findall(r"^# env:[ \t]*(.*)$", text, re.M)
    # The bash runner counted non-empty lines of the joined output.
    counted = [line for line in env_lines if line]
    declared = []
    keys = []
    refuse = ""
    if len(counted) > 1:
        refuse = "ambiguous: %d '# env:' lines (one is allowed)" % len(counted)
    elif len(counted) == 1:
        try:
            words = shlex.split(counted[0])
        except ValueError:
            words = counted[0].split()
        for kv in words:
            if not kv:
                continue
            key = kv.split("=", 1)[0]
            if key in POLICY_KEYS:
                refuse = "fixture sets policy key %s" % key
                break
            if key in keys:
                refuse = "ambiguous: %s declared twice" % key
                break
            keys.append(key)
            declared.append(kv)
    m = re.search(r"^# settings:[ \t]*(.*)$", text, re.M)
    # "none" is a home nobody has run the app in: no settings file at all,
    # so the defaults a first launch actually gets are what's under test.
    # The runner's own default file quietly gave every script a window size
    # and an empty tab list somebody had already chosen.
    settings = None if m and m.group(1).strip() == "none" else (
        m.group(1) if m and m.group(1) else (
            '{"window_width":1100,"window_height":760,"open_tabs":[],'
            '"active_tab":"","theme":"dark"}'))
    return declared, " ".join(keys), refuse, settings


class Runner:
    def __init__(self):
        self.policy = os.environ.get("HANABI_UI_POLICY", "headless-only")
        self.exe = os.environ.get(
            "HANABI_UI_EXE", str(ROOT / "output" / "hanabi_uitest.exe"))
        self.directory = Path(os.environ.get(
            "HANABI_UI_TESTS", str(ROOT / "tests" / "ui")))
        self.timeout = float(os.environ.get("HANABI_UI_TIMEOUT", "60"))
        # The fixture's clock, pinned. The mock seeds every message time
        # relative to std::time(nullptr), so the transcript's LAYOUT
        # depends on the wall clock: whether two adjacent messages fall
        # on the same local date decides whether a 26px date divider
        # sits between them, and everything below it moves when that
        # flips. A fixed point in the past means no message is ever
        # "today". A script that's ABOUT time overrides it in its own
        # '# env:' line, which wins because those assignments come after
        # these.
        self.pin_now = os.environ.get("HANABI_UI_MOCK_NOW", "1781524800")
        self.pin_tz = os.environ.get("HANABI_UI_TZ", "UTC")
        # And its locale, for the same reason: a stamp reads "1:00 PM"
        # or "13:00" by region now, and a script asserting one shouldn't
        # belong to the machine it ran on. A locale script names its own.
        self.pin_locale = os.environ.get("HANABI_UI_LOCALE", "en_US")
        self.manifest = Path(os.environ.get(
            "HANABI_UI_MANIFEST", "/tmp/hanabi_uitest_manifest.jsonl"))
        # Sibling checkouts routinely run this suite at the same time,
        # and an isolated manifest doesn't help if every lane then
        # overwrites the same per-script logs under /tmp: the verdict
        # would be one lane's and the evidence another's.
        self.log_dir = Path(os.environ.get("HANABI_UI_LOG_DIR", "/tmp"))
        self.keep_homes = os.environ.get("HANABI_UI_KEEP_HOMES", "0") == "1"
        self.seed = os.environ.get("HANABI_UI_SEED", "")
        jobs = os.environ.get("HANABI_UI_JOBS", "")
        self.jobs = int(jobs) if jobs.isdigit() and int(jobs) > 0 else default_jobs()
        self.exe_sha = ""
        self.src_head = "unknown"
        self.src_dirty = "null"
        self.run_id = ""
        self.suite_tmp = None
        self.print_lock = threading.Lock()
        self.interrupted = supervisor.Interrupted()
        self.uncertain = 0
        self.records = []

    def say(self, line=""):
        with self.print_lock:
            print(line, flush=True)

    def prepare(self):
        self.log_dir.mkdir(parents=True, exist_ok=True)
        self.manifest.write_text("")
        self.exe_sha = sha256_of(self.exe)
        head = subprocess.run(
            ["git", "-C", str(ROOT), "rev-parse", "HEAD"],
            capture_output=True, text=True)
        if head.returncode == 0:
            self.src_head = head.stdout.strip()
            status = subprocess.run(
                ["git", "-C", str(ROOT), "status", "--porcelain"],
                capture_output=True, text=True)
            lines = [l for l in status.stdout.splitlines() if l]
            self.src_dirty = str(sum(1 for l in lines if not l.startswith("??")))
        self.run_id = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()) + "-%d" % os.getpid()
        # One temp ROOT for the whole run, one SUBDIRECTORY per script
        # inside it. The per-script dir is what makes a script hermetic;
        # the shared root is what keeps it cheap.
        self.suite_tmp = Path(tempfile.mkdtemp(prefix="hanabi_uitest_home.", dir="/tmp"))

    def scripts(self):
        found = sorted(self.directory.glob("*.e2e"))
        if not self.seed:
            return found
        # Order is not a precondition, and a shuffled run has to be
        # reproducible from the seed it prints. This keeps awk's
        # srand(seed+i) sequence, which is what existing seeds mean;
        # one awk for the whole list rather than one per script.
        out = subprocess.run(
            ["awk", "-v", "s=%s" % self.seed, "-v", "n=%d" % len(found),
             'BEGIN{for(i=0;i<n;i++){srand(s+i); printf "%.9f %d\\n", rand(), i}}'],
            capture_output=True, text=True)
        order = []
        for line in sorted(out.stdout.splitlines()):
            order.append(found[int(line.split()[1])])
        return order or found

    def base_record(self, job, decision, reason, effective, result):
        return (
            '{"run_id":"%s","script":"%s","script_sha256":"%s","exe":"%s",'
            '"exe_sha256":"%s","source_head":"%s","source_dirty_files":%s,'
            '"policy":"%s","declared_mode":"%s","effective_mode":"%s",'
            '"decision":"%s","reason":"%s","fixture_env_keys":"%s",'
            '"launched":false,"rc":null,"result":"%s","gfx_init_logged":null}'
            % (self.run_id, json_str(job["name"]), job["sha"],
               json_str(self.exe), self.exe_sha, self.src_head,
               self.src_dirty, self.policy, job["declared_mode"], effective,
               decision, json_str(reason), job["fixture_keys"], result))

    def run_one(self, job):
        name = job["name"]
        log = self.log_dir / ("hanabi_uitest_%s.log" % name)
        # THIS SCRIPT'S OWN HOME. Everything the app can persist -- the
        # settings file, the disk cache, the token store -- is addressed
        # relative to HOME or to an explicit env override, so pointing
        # all three inside a per-script directory is the whole of the
        # isolation. A script can't read what another one wrote, and it
        # can't be made to pass by what ran before it, or beside it.
        home = self.suite_tmp / name
        settings_dir = home / "Library" / "Application Support" / "hanabi"
        settings_dir.mkdir(parents=True, exist_ok=True)
        if job["settings"] is not None:
            (settings_dir / "settings.json").write_text(job["settings"] + "\n")
        # A FRESH on-disk cache per script, inside its own home. The
        # cache is where an unconfirmed local-first OUTBOX entry lives,
        # and the next launch restores and retries it by design.
        cache = home / "cache" / name
        cache.mkdir(parents=True, exist_ok=True)

        policy_env = (["HANABI_E2E_HEADLESS_ONLY=1"]
                      if self.policy == "headless-only" else [])
        # The pasteboard the app may read is a PRIVATE named board,
        # unique per script, set after the fixture's env so no '# env:'
        # line can point a run at the user's general pasteboard.
        pasteboard = "hanabi-e2e-%s-%d-%d" % (name, os.getpid(), int(time.time()))
        record = home / "supervise.json"
        token = "%s:%s:%s:%d" % (
            self.run_id, name,
            hashlib.sha256(os.urandom(16)).hexdigest()[:16], int(time.time()))
        # env(1) in the argv, as before: the supervisor passes no env=
        # dict, and the three policy variables are unset by name before
        # anything the fixture declared is applied.
        cmd = [
            "env", "-u", "HANABI_E2E_WINDOWED", "-u", "HANABI_E2E_HEADLESS_ONLY",
            "-u", "HANABI_UI_POLICY",
            "HOME=%s" % home,
            "HANABI_CONFIG=%s" % (home / "no-such-config.json"),
            "HANABI_SETTINGS_JSON=%s" % (home / "no-such-endpoints.json"),
            "HANABI_CACHE_DIR=%s" % cache,
            "TZ=%s" % self.pin_tz,
            "HANABI_MOCK_NOW=%s" % self.pin_now,
            "HANABI_LOCALE=%s" % self.pin_locale,
            "HANABI_TOKEN_FILE=%s" % (home / "token.json"),
            "HANABI_BACKEND=mock",
            *job["declared_env"], *policy_env,
            "HANABI_PASTEBOARD_NAME=%s" % pasteboard,
            self.exe, "--e2e", str(job["path"]),
        ]
        for stale in (record, Path(str(record) + ".tmp")):
            stale.unlink(missing_ok=True)
        started = time.monotonic()
        log_fd = os.open(str(log), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        try:
            rec, rc = supervisor.supervise(
                cmd, self.timeout, 2, log_fd, supervisor.Ops(),
                interrupted=self.interrupted, token=token)
        finally:
            os.close(log_fd)
        rec["token"] = token
        supervisor.write_record(str(record), rec)
        # The verdict comes from the validated record on disk, never
        # from the exit code the supervisor happened to return.
        verdict = classify_record.verdict(str(record), token)
        result, why = verdict["result"], verdict["reason"]
        cleanup_state = verdict["cleanup"]
        pid = verdict["root_pid"] or 0
        sup_json = json.dumps(verdict["record"], sort_keys=True)
        try:
            gfx = "Gfx init:" in log.read_text(errors="replace")
        except OSError:
            gfx = False
        if job["effective_mode"] == "headless" and gfx:
            result = "mode_mismatch"
        line = (
            '{"run_id":"%s","script":"%s","script_sha256":"%s","exe":"%s",'
            '"exe_sha256":"%s","source_head":"%s","source_dirty_files":%s,'
            '"policy":"%s","declared_mode":"%s","effective_mode":"%s",'
            '"decision":"selected","reason":"","fixture_env_keys":"%s",'
            '"launched":true,"pid":%s,"rc":%s,"result":"%s","reason":"%s",'
            '"gfx_init_logged":%s,"log":"%s","seconds":%.3f,"supervisor":%s}'
            % (self.run_id, json_str(name), job["sha"], json_str(self.exe),
               self.exe_sha, self.src_head, self.src_dirty, self.policy,
               job["declared_mode"], job["effective_mode"],
               job["fixture_keys"], pid, rc, result, json_str(why),
               "true" if gfx else "false", json_str(str(log)),
               time.monotonic() - started, sup_json))
        if result == "pass":
            self.say("  %-34s PASS" % name)
        else:
            shown = ["  %-34s %s (rc=%s)  %s" % (name, result.upper(), rc, log)]
            try:
                hits = [l for l in log.read_text(errors="replace").splitlines()
                        if re.search(r"E2E ERROR|TIMEOUT|FAIL", l)][:8]
            except OSError:
                hits = []
            shown += ["      " + h for h in hits]
            self.say("\n".join(shown))
        return {"index": job["index"], "name": name, "line": line,
                "result": result, "decision": "selected",
                "uncertain": cleanup_state != "certain"}

    def run(self, argv):
        if argv:
            print("run_ui_tests.sh: takes no script names (%d given: %s)."
                  % (len(argv), " ".join(argv)), file=sys.stderr)
            print("  select scripts with HANABI_UI_TESTS=<dir of .e2e files>",
                  file=sys.stderr)
            return 64
        if self.policy not in ("headless-only", "all"):
            print("run_ui_tests.sh: HANABI_UI_POLICY='%s' is not a policy "
                  "(headless-only|all)" % self.policy, file=sys.stderr)
            return 65
        if is_armed(os.environ.get("HANABI_E2E_WINDOWED")):
            print("run_ui_tests.sh: refusing to run: HANABI_E2E_WINDOWED='%s' "
                  "is set in this shell." % os.environ["HANABI_E2E_WINDOWED"],
                  file=sys.stderr)
            print("  a script's mode is declared in its own '# env:' line and "
                  "nowhere else; unset it and rerun.", file=sys.stderr)
            return 66
        if os.environ.get("HANABI_E2E_HEADLESS_ONLY"):
            print("run_ui_tests.sh: refusing to run: HANABI_E2E_HEADLESS_ONLY='%s' "
                  "is set in this shell." % os.environ["HANABI_E2E_HEADLESS_ONLY"],
                  file=sys.stderr)
            print("  that variable is this runner's to set, from "
                  "HANABI_UI_POLICY; unset it and rerun.", file=sys.stderr)
            return 66
        if not os.access(self.exe, os.X_OK):
            print("ERROR: %s not found. Build it with 'zig build uitest-build'."
                  % self.exe, file=sys.stderr)
            return 2

        # On the main thread, once: a dead child has to stay a zombie
        # until its supervisor waits for it, or the pid is free to name
        # somebody else.
        supervisor.Ops().reset_sigchld()

        def on_term(_signum, _frame):
            self.interrupted.flag = True
        signal.signal(signal.SIGTERM, on_term)
        signal.signal(signal.SIGINT, on_term)
        signal.signal(signal.SIGHUP, on_term)

        self.prepare()
        started = time.monotonic()
        try:
            return self.execute(started)
        finally:
            self.cleanup()

    def cleanup(self):
        if self.manifest and self.manifest.exists():
            with open(self.manifest, "a") as f:
                f.write('{"run_id":"%s","record":"cleanup",'
                        '"supervisors_at_exit":0,"supervisors_joined":0,'
                        '"signals_sent":0,"uncertain_cleanups":%s}\n'
                        % (self.run_id, self.uncertain))
        if self.uncertain == 0:
            print("  cleanup: uncertain=0 (every supervisor observed its group "
                  "empty and no escaped process OBSERVED; a process outside "
                  "the session is invisible to the group, by construction)")
        else:
            print("  CLEANUP UNCERTAIN: %s supervisor record(s) report processes "
                  "left in the group or escaped from the session; see the "
                  "manifest" % self.uncertain)
        if self.suite_tmp is not None:
            if self.keep_homes:
                print("kept per-test homes under %s" % self.suite_tmp)
            else:
                shutil.rmtree(self.suite_tmp, ignore_errors=True)

    def execute(self, started):
        found = self.scripts()
        if not found:
            print("no .e2e scripts in %s" % self.directory)
            return 0
        jobs, settled = [], []
        for index, path in enumerate(found):
            text = path.read_text(errors="replace")
            declared, keys, refuse, settings = parse_fixture(text)
            windowed = ""
            for kv in declared:
                if kv.startswith("HANABI_E2E_WINDOWED="):
                    windowed = kv.split("=", 1)[1]
            job = {
                "index": index, "path": path, "name": path.stem,
                "sha": sha256_of(path), "declared_env": declared,
                "fixture_keys": keys, "settings": settings,
                "declared_mode": "windowed" if is_armed(windowed) else "headless",
            }
            if refuse:
                decision, reason = "refused", refuse
            elif self.policy == "headless-only" and job["declared_mode"] == "windowed":
                decision = "skipped"
                reason = ("policy headless-only: script declares "
                          "HANABI_E2E_WINDOWED=%s" % windowed)
            else:
                job["effective_mode"] = job["declared_mode"]
                jobs.append(job)
                continue
            settled.append({
                "index": index, "name": job["name"], "decision": decision,
                "result": decision, "uncertain": False,
                "line": self.base_record(job, decision, reason, "none", decision),
                "shown": "  %-34s %s  (%s)" % (job["name"], decision.upper(), reason),
            })

        print("=== scripted UI tests (%s) === policy: %s === manifest: %s"
              % (self.directory, self.policy, self.manifest))
        if self.seed:
            print("=== shuffled order, seed %s ===" % self.seed)
        for row in settled:
            print(row.pop("shown"))

        headless = [j for j in jobs if j["effective_mode"] == "headless"]
        windowed = [j for j in jobs if j["effective_mode"] != "headless"]
        done = []
        if headless:
            with concurrent.futures.ThreadPoolExecutor(
                    max_workers=min(self.jobs, len(headless))) as pool:
                done += list(pool.map(self.run_one, headless))
        # Real windows, one at a time and alone. See the module header.
        for job in windowed:
            done.append(self.run_one(job))

        rows = sorted(settled + done, key=lambda r: r["index"])
        self.uncertain = sum(1 for r in rows if r["uncertain"])
        with open(self.manifest, "a") as f:
            for row in rows:
                f.write(row["line"] + "\n")

        def count(**want):
            return sum(1 for r in rows if all(r[k] == v for k, v in want.items()))
        records, selected = len(rows), count(decision="selected")
        skipped, refused = count(decision="skipped"), count(decision="refused")
        results = {k: count(result=k) for k in
                   ("pass", "fail", "timeout", "mode_mismatch",
                    "unsupervised", "aborted")}
        failed = [r["name"] for r in rows
                  if r["decision"] == "selected" and r["result"] != "pass"]
        print("----------------------------------------")
        print("  policy %s: %d scripts = %d selected + %d skipped + %d refused"
              % (self.policy, records, selected, skipped, refused))
        print("  selected: %d passed, %d failed, %d timed out, %d "
              "mode-mismatch, %d unsupervised, %d aborted"
              % (results["pass"], results["fail"], results["timeout"],
                 results["mode_mismatch"], results["unsupervised"],
                 results["aborted"]))
        print("  cleanup:  %d uncertain supervisor record(s)" % self.uncertain)
        print("  manifest: %s" % self.manifest)
        print("  wall: %.2f s (%d headless at %d jobs, %d windowed serial)"
              % (time.monotonic() - started, len(headless),
                 min(self.jobs, len(headless)) if headless else 0, len(windowed)))
        rc = 0
        if (records != len(found) or selected + skipped + refused != records
                or sum(results.values()) != selected):
            print("  MANIFEST BROKEN: records do not reconcile with the scripts "
                  "found", file=sys.stderr)
            rc = 3
        if refused:
            print("  refused fixtures are a configuration error; see the "
                  "manifest reasons", file=sys.stderr)
            rc = 2
        if any(results[k] for k in results if k != "pass"):
            print("  failed: %s" % " ".join(failed), file=sys.stderr)
            if self.seed:
                print("  reproduce this order with HANABI_UI_SEED=%s" % self.seed,
                      file=sys.stderr)
            rc = rc or 1
        return rc


if __name__ == "__main__":
    os.chdir(ROOT)
    sys.exit(Runner().run(sys.argv[1:]))
