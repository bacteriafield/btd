# Makefile: one entry point for building, testing and checking btd.
#
# CMake stays the build system: this file only drives it, plus uv (tests,
# benchmark, Python checks), bun (the docs site) and docker or podman. Every
# recipe prints the command it runs, so each step can also be run by hand.
#
#   make                  build btd in ./build (the default goal)
#   make help             list every target and variable
#   make test             build, then run the unit and compat tests
#   make check            what CI's lint and test jobs check, locally
#   make PREFIX=/usr && sudo make install
#
# Variables are set on the command line: `make BUILD_TYPE=Debug`. Giving a
# configure variable (BUILD_TYPE, PREFIX, SANITIZE, GENERATOR, CMAKE_ARGS)
# configures the build directory again with it; without one, the directory
# keeps the configuration it already has.

# ------------------------------------------------------------------------
# Make itself
# ------------------------------------------------------------------------

# Recipes run in bash, and stop at the first failing command, including one
# in the middle of a pipe.
SHELL := bash
.SHELLFLAGS := -eu -o pipefail -c

# A recipe that fails leaves no half-written target behind: a cmake that
# fails while configuring removes CMakeCache.txt, so the next run
# configures again instead of trusting a broken build directory.
.DELETE_ON_ERROR:

# Targets run one after another. CMake already builds in parallel, and two
# targets sharing ./build at the same time (lint-c and test, say) would race
# on it. `make -j` is still passed to CMake when it generates Makefiles.
.NOTPARALLEL:

# No implicit rules: every target here is spelled out.
MAKEFLAGS += --no-builtin-rules

.DEFAULT_GOAL := build

# ------------------------------------------------------------------------
# Variables
# ------------------------------------------------------------------------

# Configure variables: what CMake is configured with.
BUILD_DIR  := build
BUILD_TYPE := Release
PREFIX     := /usr/local
SANITIZE   :=
CMAKE_ARGS :=
# Ninja when it is installed, as CI and the Dockerfile use; Make otherwise.
GENERATOR  := $(if $(shell command -v ninja),Ninja,Unix Makefiles)

# Other build directories, for the debug and sanitize targets.
DEBUG_DIR := build-debug
SAN_DIR   := build-sanitize

# Extra arguments for the tests, the benchmark and `make run`.
PYTEST_ARGS :=
BENCH_ARGS  :=
ARGS        :=

# Staging directory for `make install`, as packaging scripts expect it:
# from the environment or the command line.
DESTDIR ?=

# Tools.
CMAKE  := cmake
CTEST  := ctest
UV     := uv
BUN    := bun
DOCKER := $(firstword $(foreach t,docker podman,$(if $(shell command -v $t),$t)) docker)
IMAGE  := btd

# sudo for the commands that need root, unless this is root already.
SUDO := $(if $(filter 0,$(shell id -u)),,sudo)

# What `make deps` installs besides scripts/deps.sh --build: clang-format
# (in clang-tools-extra), the sanitizer runtimes, and uv for the tests
# unless one is already on the PATH (say, from uv's own installer).
DEV_PKGS := clang-tools-extra libasan libubsan $(if $(shell command -v uv),,uv)

# The options every configure passes to CMake.
CMAKE_CONFIGURE = -G "$(GENERATOR)" \
	-DCMAKE_BUILD_TYPE=$(BUILD_TYPE) \
	-DCMAKE_INSTALL_PREFIX=$(PREFIX) \
	-DBTD_SANITIZE=$(SANITIZE) \
	$(CMAKE_ARGS)

# The tests and the benchmark find the build through BTD_BUILD_DIR
# (testkit/paths.py); an absolute path works from any directory.
TEST_ENV = BTD_BUILD_DIR=$(abspath $(BUILD_DIR))

# $(call require,program,hint): stop early, saying how to get a program
# that is missing, instead of failing halfway through a recipe.
require = @command -v $(1) >/dev/null || { echo "error: $(1) not found. $(2)" >&2; exit 1; }

# ------------------------------------------------------------------------
# Configuring
# ------------------------------------------------------------------------

# CMakeCache.txt marks a configured build directory. It is made the first
# time, and again whenever a configure variable is given on the command
# line, so `make PREFIX=/usr` takes the new prefix instead of silently
# keeping the old one. Running cmake again with unchanged options rebuilds
# nothing.
CONFIG_VARS := BUILD_TYPE PREFIX SANITIZE GENERATOR CMAKE_ARGS
ifneq ($(filter command,$(foreach v,$(CONFIG_VARS),$(origin $v))),)
RECONFIGURE := FORCE
endif

$(BUILD_DIR)/CMakeCache.txt: $(RECONFIGURE)
	$(CMAKE) -S . -B $(BUILD_DIR) $(CMAKE_CONFIGURE)

.PHONY: FORCE
FORCE:

# ------------------------------------------------------------------------
# Targets. A `## text` after a target is its line in `make help`, and a
# `##@ text` line starts a section there.
# ------------------------------------------------------------------------

##@ Building

.PHONY: all build configure debug sanitize run

all: build

build: $(BUILD_DIR)/CMakeCache.txt ## Build btd, its libdnf5 module, the translations and the test library
	$(CMAKE) --build $(BUILD_DIR)

configure: ## Configure the build directory again, with the variables given now
	$(CMAKE) -S . -B $(BUILD_DIR) $(CMAKE_CONFIGURE)

debug: ## Build without optimizations, with debug info, in build-debug
	$(MAKE) build BUILD_DIR=$(DEBUG_DIR) BUILD_TYPE=Debug

sanitize: ## Build with AddressSanitizer and UBSan in build-sanitize
	$(MAKE) build BUILD_DIR=$(SAN_DIR) SANITIZE=address,undefined

# BTD_LIBDIR points btd at the libdnf5 module of this build instead of the
# installed one. A transaction run as a user elevates, and the elevated btd
# loads the installed module: run it as root to try the built one.
run: build ## Run the btd just built: make run ARGS="-s neovim"
	BTD_LIBDIR=$(abspath $(BUILD_DIR)) $(BUILD_DIR)/btd $(ARGS)

##@ Testing

.PHONY: test test-unit test-compat test-system test-all test-sanitize ctest bench bench-queries bench-transactions

# -n auto spreads the tests over every core (pytest-xdist). Tests that need
# Fedora, root or a container skip themselves elsewhere, saying why.
test: build ## Run the unit and compat tests, as CI does
	$(TEST_ENV) $(UV) run pytest -n auto $(PYTEST_ARGS) tests/unit tests/compat

test-unit: build ## Run the unit tests: the C functions, called from Python
	$(TEST_ENV) $(UV) run pytest -n auto $(PYTEST_ARGS) tests/unit

test-compat: build ## Run the compat tests: btd and dnf5 on the same queries
	$(TEST_ENV) $(UV) run pytest -n auto $(PYTEST_ARGS) tests/compat

# They install and remove packages, so they run on their own, one at a time.
test-system: build ## Run the transaction tests (they change the system: containers only)
	$(TEST_ENV) $(UV) run pytest $(PYTEST_ARGS) tests/system

test-all: test test-system ## Run every test

# As CI's sanitizers job. pytest runs from .venv, not through `uv run`: the
# preloaded sanitizer runtimes would otherwise instrument uv itself. Leaks
# are not reported, as btd answers one command and exits.
test-sanitize: sanitize ## Run the unit tests under AddressSanitizer and UBSan
	$(UV) sync
	libs=$$(ldd $(SAN_DIR)/libbtdtest.so | awk '/lib(a|ub)san/ { print $$3 }'); \
	BTD_BUILD_DIR=$(abspath $(SAN_DIR)) \
	ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
	LD_PRELOAD="$$(echo $$libs)" .venv/bin/pytest $(PYTEST_ARGS) tests/unit

ctest: build ## Run the tests through CTest instead of pytest
	$(CTEST) --test-dir $(BUILD_DIR) --output-on-failure

bench: bench-queries bench-transactions ## Benchmark btd against dnf5: make bench BENCH_ARGS="--runs 7"

bench-queries: build ## Benchmark the queries only, without root
	$(TEST_ENV) $(UV) run btd-bench $(BENCH_ARGS)

# The question is always answered with a no, so nothing changes. Only the
# benchmark gets root, and it leaves no files of root's in the source tree.
bench-transactions: build ## Time an install and a removal until they ask (sudo)
	$(UV) sync --quiet
	$(SUDO) env PYTHONDONTWRITEBYTECODE=1 $(TEST_ENV) .venv/bin/btd-bench --only "until it asks" $(BENCH_ARGS)

##@ Checking and formatting

.PHONY: check lint lint-c lint-py format format-c format-py

check: lint test ## Run CI's lint job and the tests

lint: lint-c lint-py ## Check the C and Python style, and the Python types

# CMake defines the format targets only when it finds clang-format, so a
# build configured before clang-format was installed is configured again.
define clang_format_ready
$(call require,clang-format,Install it with: sudo dnf install clang-tools-extra)
@if grep -q '^CLANG_FORMAT:FILEPATH=.*NOTFOUND' $(BUILD_DIR)/CMakeCache.txt; then \
	$(CMAKE) -S . -B $(BUILD_DIR) >/dev/null; \
fi
endef

lint-c: $(BUILD_DIR)/CMakeCache.txt ## Check the C sources against .clang-format
	$(clang_format_ready)
	$(CMAKE) --build $(BUILD_DIR) --target format-check

lint-py: ## Check the Python code with ruff, and its types with mypy (strict)
	$(UV) run ruff check .
	$(UV) run ruff format --check .
	$(UV) run mypy

format: format-c format-py ## Rewrite the C and Python sources in the project's style

format-c: $(BUILD_DIR)/CMakeCache.txt ## Rewrite the C sources with clang-format
	$(clang_format_ready)
	$(CMAKE) --build $(BUILD_DIR) --target format

format-py: ## Rewrite the Python code with ruff format
	$(UV) run ruff format .

##@ Translations

.PHONY: pot po-update

# The rules are in cmake/Translations.cmake. The catalogs themselves are
# compiled by `make build`.
pot: $(BUILD_DIR)/CMakeCache.txt ## Collect the messages of the sources into po/btd.pot
	$(call require,xgettext,Install it with: sudo dnf install gettext)
	$(CMAKE) --build $(BUILD_DIR) --target pot

po-update: ## Bring every po/<lang>.po up to date with po/btd.pot
	for po in po/*.po; do msgmerge --quiet --update --backup=off --no-wrap "$$po" po/btd.pot; done

##@ Installing

.PHONY: install install-strip uninstall

# The prefix is compiled into btd (where it finds its libdnf5 module and its
# translations), so it is chosen when building, not when installing:
#
#   make PREFIX=/usr && sudo make install
#
# install builds what is out of date and installs with the configured
# prefix; given another PREFIX, it stops instead of installing a btd that
# would look for its files in the wrong place.
install: ## Install the build: make PREFIX=/usr && sudo make install
	@test -f $(BUILD_DIR)/CMakeCache.txt || \
		{ echo "error: $(BUILD_DIR) is not configured. Build first, as your user: make" >&2; exit 1; }
	@configured=$$(sed -n 's/^CMAKE_INSTALL_PREFIX:PATH=//p' $(BUILD_DIR)/CMakeCache.txt); \
	if [ "$(origin PREFIX)" = "command line" ] && [ "$$configured" != "$(PREFIX)" ]; then \
		echo "error: $(BUILD_DIR) is configured for $$configured. Build first, as your user: make PREFIX=$(PREFIX)" >&2; \
		exit 1; \
	fi
	$(CMAKE) --build $(BUILD_DIR)
	DESTDIR=$(DESTDIR) $(CMAKE) --install $(BUILD_DIR) $(INSTALL_FLAGS)

install-strip: ## Install, with the debug symbols stripped
	$(MAKE) install INSTALL_FLAGS=--strip

# CMake lists every file it installed in install_manifest.txt, without
# DESTDIR: give uninstall the DESTDIR install had. The only directory that
# is btd's alone, <libdir>/btd, goes too; the locale directories are shared
# with other packages, so they stay.
uninstall: ## Remove the files the last make install installed (same DESTDIR)
	@test -f $(BUILD_DIR)/install_manifest.txt || \
		{ echo "error: $(BUILD_DIR)/install_manifest.txt not found: nothing was installed from $(BUILD_DIR)" >&2; exit 1; }
	sed 's|^|$(DESTDIR)|' $(BUILD_DIR)/install_manifest.txt | xargs -r -d '\n' rm -fv
	@lib=$$(grep -m1 '/btd-dnf\.so$$' $(BUILD_DIR)/install_manifest.txt || true); \
	if [ -n "$$lib" ] && [ -d "$(DESTDIR)$${lib%/*}" ]; then \
		rmdir -v --ignore-fail-on-non-empty "$(DESTDIR)$${lib%/*}"; \
	fi

##@ Docs site and container

.PHONY: docs-dev docs-build docs-preview docker docker-run

# VitePress, from bun.lock, as .github/workflows/pages.yml installs it.
node_modules: package.json bun.lock
	$(call require,$(BUN),Install it from https://bun.sh)
	$(BUN) install --frozen-lockfile
	@touch $@

docs-dev: node_modules ## Serve the docs site with live reload
	$(BUN) run docs:dev

docs-build: node_modules ## Build the docs site into docs/.vitepress/dist
	$(BUN) --bun run docs:build

docs-preview: docs-build ## Serve the built docs site
	$(BUN) run docs:preview

docker: ## Build the Fedora image with btd installed (Dockerfile)
	$(DOCKER) build -t $(IMAGE) .

docker-run: docker ## Open a shell in that image
	$(DOCKER) run --rm -it $(IMAGE)

##@ Setup and cleanup

.PHONY: deps clean distclean help

deps: ## Install what building and developing btd needs (Fedora, with sudo)
	./scripts/deps.sh --build
	$(SUDO) dnf install -y $(DEV_PKGS)

clean: ## Remove the compiled files, keeping the build's configuration
	if [ -f $(BUILD_DIR)/CMakeCache.txt ]; then $(CMAKE) --build $(BUILD_DIR) --target clean; fi

# .venv and node_modules stay: they are dependencies, not build output.
distclean: ## Remove every build directory and the tools' caches
	rm -rf $(BUILD_DIR) $(DEBUG_DIR) $(SAN_DIR)
	rm -rf .pytest_cache .mypy_cache .ruff_cache .hypothesis docs/.vitepress/dist docs/.vitepress/cache
	find . \( -path ./.venv -o -path ./node_modules -o -path ./.git \) -prune -o \
		-type d -name __pycache__ -exec rm -rf {} +

# Lists the `##` lines above, then the variables with their current values.
# Colors only on a terminal.
help: ## Show this help
	@if [ -t 1 ]; then b=$$'\e[1m'; c=$$'\e[36m'; r=$$'\e[0m'; else b= c= r=; fi; \
	printf '%sUsage:%s make [target] [VARIABLE=value...]\n' "$$b" "$$r"; \
	awk -v b="$$b" -v c="$$c" -v r="$$r" ' \
		/^##@/ { printf "\n%s%s%s\n", b, substr($$0, 5), r; next } \
		/^[a-zA-Z_-]+:.*## / { split($$0, t, ":"); sub(/.*## /, ""); printf "  %s%-15s%s %s\n", c, t[1], r, $$0 } \
	' $(firstword $(MAKEFILE_LIST)); \
	printf '\n%sVariables%s (current value)\n' "$$b" "$$r"; \
	printf "  $$c%-12s$$r %-46s %s\n" \
		BUILD_DIR   'build directory'                             '$(BUILD_DIR)' \
		BUILD_TYPE  'Release, Debug, RelWithDebInfo or MinSizeRel' '$(BUILD_TYPE)' \
		PREFIX      'installation prefix, compiled into btd'      '$(PREFIX)' \
		SANITIZE    'sanitizers, e.g. address,undefined'          '$(SANITIZE)' \
		GENERATOR   'CMake generator'                             '$(GENERATOR)' \
		CMAKE_ARGS  'more options for CMake'                      '$(CMAKE_ARGS)' \
		DESTDIR     'staging directory for install'               '$(DESTDIR)' \
		PYTEST_ARGS 'more arguments for pytest'                   '$(PYTEST_ARGS)' \
		BENCH_ARGS  'more arguments for btd-bench'                '$(BENCH_ARGS)' \
		ARGS        'arguments for make run'                      '$(ARGS)'
