# hanabi builds with `zig build`. This file is a forwarder for fingers that
# still type make: every target name below is the same step name in build.zig
# (`zig build --help` lists them all), so `make test` is `zig build test`.
#
# The graph itself -- sources, flags, generated headers, the test
# executables, the gates -- lives in build.zig and nowhere else. Do not add a
# rule here that builds anything.
#
# Knobs:   make ... TLS=0            ->  zig build ... -Dtls=false
#          make ... OPT=0            ->  zig build ... -Dopt=0   (run/live/muse are -O2 without it;
#                                         make run-dev is the fast unoptimised edit loop)
#          make ... WERROR=0         ->  zig build ... -Dwerror=false
#          make app APP_NAME=Ember   ->  zig build app -Dapp-name=Ember   (and
#          BUNDLE_ID / EXECUTABLE_NAME / URL_SCHEME the same way)

ZIG ?= zig
ZIG_FLAGS :=
ifdef TLS
ZIG_FLAGS += -Dtls=$(if $(filter 0,$(TLS)),false,true)
endif
ifdef HANABI_TLS
ZIG_FLAGS += -Dtls=$(if $(filter 0,$(HANABI_TLS)),false,true)
endif
ifdef OPT
ZIG_FLAGS += -Dopt=$(OPT)
endif
ifdef WERROR
ZIG_FLAGS += -Dwerror=$(if $(filter 0,$(WERROR)),false,true)
endif
ifdef APP_NAME
ZIG_FLAGS += -Dapp-name="$(APP_NAME)"
endif
ifdef BUNDLE_ID
ZIG_FLAGS += -Dbundle-id="$(BUNDLE_ID)"
endif
ifdef EXECUTABLE_NAME
ZIG_FLAGS += -Dexecutable-name="$(EXECUTABLE_NAME)"
endif
ifdef URL_SCHEME
ZIG_FLAGS += -Durl-scheme="$(URL_SCHEME)"
endif

.DEFAULT_GOAL := all

all output:
	@echo "make $@ -> $(ZIG) build $(ZIG_FLAGS)"
	@$(ZIG) build $(ZIG_FLAGS)

clean:
	@echo "make clean -> rm -rf .zig-cache output/objs* output/tests output/hanabi*.exe"
	@rm -rf .zig-cache output/objs* output/tests output/lib output/dev output/hanabi.exe output/hanabi_uitest.exe

clean-all:
	@echo "make clean-all -> rm -rf .zig-cache output"
	@rm -rf .zig-cache output

# `live` forwards like the rest, with one thing in front of it. The live
# socket backend needs the HANABI_JOURNAL_* environment, and the build graph
# can't refuse on it before compiling: the compiles are shared with every
# step, so gating them would make a plain build demand a live configuration
# too. Checking here is what lets a missing variable cost a second instead
# of a full build followed by a refusal. This rule builds nothing; the
# script owns the check and build.zig still owns the graph, which re-checks
# before it launches.
live:
	@bash scripts/run_live.sh --check
	@echo "make $@ -> $(ZIG) build $@ $(ZIG_FLAGS)"
	@$(ZIG) build $@ $(ZIG_FLAGS)


# `muse` is the whole consumer Muse setup in one command. It pairs this
# Mac once through the published Gadget protocol, then imports chats and
# Spaces directly from Muse with no Chrome anywhere. `muse-web` keeps the
# dedicated-Chrome fallback, and `muse-pair` does only the pairing. These
# rules build nothing; `run` still does.
muse:
	@/usr/bin/python3 scripts/run_muse.py $(MAKE) run

muse-pair:
	@/usr/bin/python3 scripts/run_muse.py --pair

muse-web:
	@/usr/bin/python3 scripts/run_muse.py --web $(MAKE) run

# Personal aliases live in .makefile.local, which is gitignored. It's
# included before the catch-all so its targets win; the empty rule stops
# Make from routing a missing .makefile.local through the %: catch-all.
.makefile.local: ;
-include .makefile.local

# Anything else must be a build.zig step of the same name. The script reads
# Zig's real step list before forwarding, so a renamed or mistyped target
# gets Hanabi's launch guidance instead of a raw graph error. It doesn't
# keep old names as aliases.
%:
	@/usr/bin/python3 scripts/make_step.py "$(ZIG)" "$@" $(ZIG_FLAGS)

.PHONY: all output clean clean-all live muse muse-pair muse-web
