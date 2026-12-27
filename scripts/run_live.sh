#!/usr/bin/env bash
# `zig build live` / `make live`: run against the live socket backend, or
# refuse. This is the one launch path that never degrades to sample data.
#
# WHY IT EXISTS BESIDE `run`. `scripts/run_app.sh` treats a missing
# configuration as "run the offline mock", which is right for the
# zero-config default and wrong for a review: the mock renders a plausible
# spread of threads, so a session spent reviewing it looks exactly like a
# session spent reviewing the live backend until somebody notices a title.
# Here a missing or malformed value stops the launch with the names, and
# the binary is only ever reached with a configuration the client itself
# calls configured().
#
# A local `.settings.json` is the ordinary input now: its default socket
# endpoint (or the first socket endpoint, when the default is Mock or
# HTTP) is what runs, with no exports to remember. The HANABI_JOURNAL_*
# environment still works when there's no file. Unlike `run`, this script
# does not read `.env`: that file is sourced over the exported
# environment, so a stale copy would quietly outrank the values somebody
# just exported for this run. Nothing about any deployment is written
# down here -- no host, no identity, no key. The contract is
# docs/SERVER_API.md, section 5.1.
#
#   scripts/run_live.sh --check   validate the environment, launch nothing
#   scripts/run_live.sh [args]    validate, then exec the app with args
#
# The launch itself puts Butterfly in front of the app, reusing the one
# already running where there is one, and hands it the same settings
# file this script just validated. The endpoint this script chose stays
# the endpoint that runs, by id -- Butterfly carries the service and
# its traffic, and it doesn't get a vote on which live socket a review
# is against. A Butterfly that won't start doesn't stop the review
# either; the launch says so and goes direct, the way it went before.
#
# `--check` is what lets `make live` refuse before it builds anything. The
# build graph cannot do that on its own: the compiles are shared with
# every other step, so gating them on this script would make a plain
# `zig build` demand a live configuration too.
set -u
ORIGINAL_CWD="$PWD"
cd "$(dirname "$0")/.."

# See scripts/butterfly_launch.py for the rules all three launches share.
# --check never reaches this: checking a configuration shouldn't start a
# service, and `make live` runs the check before it builds anything.
export_butterfly() {
    local url=""
    if [ -n "${1:-}" ]; then
        url="$(/usr/bin/python3 scripts/butterfly_launch.py --settings "$1")" || url=""
    else
        url="$(/usr/bin/python3 scripts/butterfly_launch.py)" || url=""
    fi
    if [ -n "$url" ]; then
        export HANABI_BUTTERFLY_URL="$url"
    else
        echo "==> butterfly: running without it, the way this launch ran before." >&2
    fi
}

# The endpoint file, when there is one. The helper mirrors the app's
# search order and refusals and prints only an endpoint id; pinning the
# path it found keeps the app from finding a different file from the repo
# root this script just moved to.
SETTINGS_FILE="$(/usr/bin/python3 scripts/backend_settings.py --find "$ORIGINAL_CWD")"
if [ -n "$SETTINGS_FILE" ]; then
    if ! ENDPOINT="$(/usr/bin/python3 scripts/backend_settings.py --live "$ORIGINAL_CWD")"; then
        echo "live: fix .settings.json first; this target never falls back to the offline mock." >&2
        exit 2
    fi
    if [ "${1:-}" = "--check" ]; then
        exit 0
    fi
    export HANABI_SETTINGS_JSON="$SETTINGS_FILE"
    export HANABI_BACKEND_ENDPOINT="$ENDPOINT"
    export HANABI_TOKEN_FILE=/dev/null
    export_butterfly "$SETTINGS_FILE"
    echo "==> backend: live socket (.settings.json; no mock fallback)"
    exec "${HANABI_EXE:-./output/hanabi.exe}" "$@"
fi

missing=""
invalid=""

# A name, its value. Empty reads as unset, which is what the client does
# with it too (env_or in src/api/journal_auth.cpp).
value_of() {
    local v="${!1:-}"
    printf '%s' "$v"
}

note_missing() { missing="${missing}  $1
"; }
note_invalid() { invalid="${invalid}  $1 -- $2
"; }

# A bare host, optionally host:port. The client prepends the scheme and
# appends the path itself (`ws://` + host + `/ws/chat`), so a pasted URL
# is the likely typo and it would otherwise surface much later as a
# connection that never opens, with nothing naming the variable at fault.
check_host() {
    local name="$1" v="$2"
    case "$v" in
        *[[:space:]/\?#@]*)
            note_invalid "$name" "want a bare host[:port], with no scheme or path"
            return
            ;;
    esac
    case "$v" in
        *:*)
            local host="${v%:*}" port="${v##*:}"
            case "$host" in
                ""|*:*)
                    note_invalid "$name" "want a bare host[:port]"
                    return
                    ;;
            esac
            check_port "$name" "$port" "the port after the colon"
            ;;
    esac
}

# Digits, in range. The client keeps its default for a value it cannot
# parse, which is a fine library behaviour and a bad review behaviour:
# a mistyped proxy port would dial the default proxy instead of saying so.
check_port() {
    local name="$1" v="$2" what="${3:-want a port}"
    case "$v" in
        ""|*[!0-9]*)
            note_invalid "$name" "$what, 1-65535"
            return
            ;;
    esac
    if [ "${#v}" -gt 9 ] || [ "$((10#$v))" -lt 1 ] || [ "$((10#$v))" -gt 65535 ]; then
        note_invalid "$name" "$what, 1-65535"
    fi
}

check_positive_int() {
    local name="$1" v="$2"
    case "$v" in
        ""|*[!0-9]*)
            note_invalid "$name" "want a positive whole number of seconds"
            return
            ;;
    esac
    if [ "${#v}" -gt 10 ] || [ "$((10#$v))" -lt 1 ] || [ "$((10#$v))" -gt 2147483647 ]; then
        note_invalid "$name" "want a positive whole number of seconds"
    fi
}

# The three the client requires. This list mirrors configured() in
# src/api/journal_auth.h; if that grows a field, this script is where
# the refusal picks it up.
for name in HANABI_JOURNAL_HOST HANABI_JOURNAL_MINT_HOST HANABI_JOURNAL_VERIFIER; do
    if [ -z "$(value_of "$name")" ]; then
        note_missing "$name"
    fi
done

[ -n "${HANABI_JOURNAL_HOST:-}" ] && check_host HANABI_JOURNAL_HOST "$HANABI_JOURNAL_HOST"
[ -n "${HANABI_JOURNAL_MINT_HOST:-}" ] && check_host HANABI_JOURNAL_MINT_HOST "$HANABI_JOURNAL_MINT_HOST"
case "${HANABI_JOURNAL_VERIFIER:-}" in
    *[[:space:]]*) note_invalid HANABI_JOURNAL_VERIFIER "the service identity carries no spaces" ;;
esac

# The optional ones, checked only when set. Unset and empty both mean the
# client's default, so neither is something to refuse over.
# The proxy's port is its own variable, so a colon here is a typo the
# host check alone would wave through.
case "${HANABI_JOURNAL_PROXY_HOST:-}" in
    *:*)
        note_invalid HANABI_JOURNAL_PROXY_HOST "host only; its port is HANABI_JOURNAL_PROXY_PORT"
        ;;
    ?*) check_host HANABI_JOURNAL_PROXY_HOST "$HANABI_JOURNAL_PROXY_HOST" ;;
esac
[ -n "${HANABI_JOURNAL_PROXY_PORT:-}" ] && check_port HANABI_JOURNAL_PROXY_PORT "$HANABI_JOURNAL_PROXY_PORT"
[ -n "${HANABI_JOURNAL_VALIDITY_SECS:-}" ] &&
    check_positive_int HANABI_JOURNAL_VALIDITY_SECS "$HANABI_JOURNAL_VALIDITY_SECS"
[ -n "${HANABI_JOURNAL_WEB_ORIGIN:-}" ] && check_host HANABI_JOURNAL_WEB_ORIGIN "$HANABI_JOURNAL_WEB_ORIGIN"
if [ -n "${HANABI_JOURNAL_WEB_ORIGIN:-}" ] && [ -z "${HANABI_JOURNAL_WEB_VERIFIER:-}" ]; then
    note_invalid HANABI_JOURNAL_WEB_VERIFIER "required with HANABI_JOURNAL_WEB_ORIGIN; the companion isn't inferred"
fi
if [ -z "${HANABI_JOURNAL_WEB_ORIGIN:-}" ] && [ -n "${HANABI_JOURNAL_WEB_VERIFIER:-}" ]; then
    note_invalid HANABI_JOURNAL_WEB_ORIGIN "required with HANABI_JOURNAL_WEB_VERIFIER"
fi
case "${HANABI_JOURNAL_WEB_VERIFIER:-}" in
    *[[:space:]]*) note_invalid HANABI_JOURNAL_WEB_VERIFIER "the service identity carries no spaces" ;;
esac
case "${HANABI_JOURNAL_APP_ID:-}" in
    "") ;;
    *[!0-9]*)
        note_invalid HANABI_JOURNAL_APP_ID "digits only, at most 20; the client would drop this one silently"
        ;;
    *)
        if [ "${#HANABI_JOURNAL_APP_ID}" -gt 20 ]; then
            note_invalid HANABI_JOURNAL_APP_ID "digits only, at most 20; the client would drop this one silently"
        fi
        ;;
esac

if [ -n "$missing" ] || [ -n "$invalid" ]; then
    {
        echo "live: the live socket backend isn't configured, so there's nothing to run."
        echo "     This target never falls back to the offline mock."
        echo
        if [ -n "$missing" ]; then
            echo "Missing or empty:"
            printf '%s' "$missing"
            echo
        fi
        if [ -n "$invalid" ]; then
            echo "Set, but not usable as written:"
            printf '%s' "$invalid"
            echo
        fi
        cat <<'EOF'
No .settings.json was found. Either write one (see
.settings.example.json), or export these in your shell (this target
doesn't read .env):

  HANABI_JOURNAL_HOST        host serving the session socket, bare host[:port]
  HANABI_JOURNAL_MINT_HOST   where the local provider mints a credential,
                        bare host[:port]
  HANABI_JOURNAL_VERIFIER    service identity the credential is minted against

Optional, with the client's defaults:

  HANABI_JOURNAL_PROXY_HOST  127.0.0.1   local forward proxy
  HANABI_JOURNAL_PROXY_PORT  10054       its port
  HANABI_JOURNAL_VALIDITY_SECS 10800     requested credential lifetime
  HANABI_JOURNAL_APP_ID      empty       app identity your deployment issued
                                    this client; digits only
  HANABI_JOURNAL_WEB_ORIGIN  empty       the web companion's origin,
                                    bare host[:port]
  HANABI_JOURNAL_WEB_VERIFIER empty      its service identity; required
                                    whenever the origin is set

docs/SERVER_API.md section 5.1 is the contract, including why the local
proxy isn't optional decoration. The values themselves belong to your
deployment and aren't in this repository. Export them, then:

  make live
EOF
    } >&2
    exit 2
fi

if [ "${1:-}" = "--check" ]; then
    exit 0
fi

# Select the socket backend outright, whatever the shell or the config
# file asked for. The environment outranks the config file in Config::
# from_env, so this one line settles both.
export HANABI_BACKEND=journal
export HANABI_BACKEND_ENDPOINT=environment

# A stored device-code token would otherwise take the run back: main()
# adopts one when no token is configured and, if the config file also
# carries a base URL, switches the backend to http on the spot. That is
# a sensible convenience for `run` and a silent wrong backend here, so
# this launch has no stored token to adopt. The rest of the config file
# (display bases, budgets) still applies.
export HANABI_TOKEN_FILE=/dev/null

# No settings file to hand over here, because the environment describes
# this socket and Butterfly describes files. It still comes up for the
# chat services beside the review, and the app keeps the environment's
# endpoint by the name this script just exported.
export_butterfly ""

# No value is printed. The host is somebody's deployment, and a terminal
# is where screenshots come from.
echo "==> backend: live socket (HANABI_JOURNAL_* configured; no mock fallback)"
exec "${HANABI_EXE:-./output/hanabi.exe}" "$@"
