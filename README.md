# Better Than DNF

[![CI](https://github.com/bacteriafield/btd/actions/workflows/ci.yml/badge.svg)](https://github.com/bacteriafield/btd/actions/workflows/ci.yml)
[![Copr build status](https://copr.fedorainfracloud.org/coprs/bacteriafield/btd/package/btd/status_image/last_build.png)](https://copr.fedorainfracloud.org/coprs/bacteriafield/btd/package/btd/)
[![Release](https://img.shields.io/github/v/release/bacteriafield/btd)](https://github.com/bacteriafield/btd/releases/latest)

BTD (Better Than DNF) - An RPM package manager for Fedora, written in C

btd does what dnf5 does, on the same system and with the same results, but
answers queries **over 10x faster** by reading dnf5's own cache
directly. Installs, upgrades and removals are libdnf5 transactions. One
search covers the enabled repositories and
[Copr](https://copr.fedorainfracloud.org), and installs enable the Copr
project a package needs.

<p align="center">
  <img src="docs/benchmark.svg" width="760"
       alt="Bar chart of time per command. Search: btd 100 ms, dnf5 2,240 ms. Info: btd 88 ms, dnf5 2,644 ms. List installed: btd 19 ms, dnf5 266 ms. Provides a file: btd 100 ms, dnf5 2,401 ms. Install, nothing to do: btd 58 ms, dnf5 1,841 ms. Autoremove, nothing to do: btd 43 ms, dnf5 405 ms.">
</p>

- [Install](#install)
- [Usage](#usage)
- [Benchmarks](#benchmarks)
- [How it works](#how-it-works)
- [Autoremove](#autoremove)
- [Architecture](#architecture)
- [Development](#development)
- [Translations](#translations)

## Install

btd runs on Fedora only. From the latest GitHub release (x86_64):

```sh
git clone https://github.com/bacteriafield/btd && cd btd
./scripts/install.sh          # or a given version: ./scripts/install.sh 0.0.1
```

`scripts/deps.sh` installs what btd needs to run (dnf5, dnf5-plugins and
two small libraries dnf5 already brings); `install.sh` calls it first.

From source:

```sh
./scripts/deps.sh --build     # adds cmake, a compiler and the headers
cmake -G Ninja -B build -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
sudo cmake --install build
```

Quick install:

```sh
curl -fsSL https://raw.githubusercontent.com/bacteriafield/btd/main/scripts/install.sh | bash
```

Once the Copr project is published:

```sh
sudo dnf copr enable bacteriafield/btd
sudo dnf install btd
```

## Usage

```sh
btd                           # upgrade the system
btd neovim                    # search, then pick numbers to install: 1 3 2-4
btd -s neovim                 # search only
btd -i obs-studio -y          # install, falling back to Copr
btd -i <owner/project/pkg>    # install pkg from that Copr project
btd -u / btd -r <pkg>         # upgrade / remove
btd autoremove                # or -a: remove dependencies nothing needs anymore
btd history undo 42           # take back a transaction
```

| Answered from dnf5's cache | Run through libdnf5 | Left to dnf5 |
|---|---|---|
| `search`, `info`, `list`, `check-upgrade`, `provides`, `leaves`, `repo list`, and installs with nothing to do | `install`, `upgrade`, `remove`, `autoremove`, `downgrade`, `reinstall`, `distro-sync`, `swap`, `mark`, `group install\|remove\|upgrade`, `history undo\|redo\|rollback`, `makecache`, `clean` | everything else: `repoquery`, `advisory`, `offline`, `system-upgrade`, `builddep`..., and any option btd does not know |

Transactions take dnf5's usual options: `--best`, `--no-best`,
`--allowerasing`, `--skip-broken`, `--skip-unavailable`, `--refresh`,
`--downloadonly`, `--minimal`, `--security` and the other advisory types,
`--advisories=`, `--repo=`, `--enable-repo=`, `--disable-repo=`,
`--setopt=`, `--releasever=` and `--installroot=`.

`btd --help` lists btd's own options. Config lives in
`$XDG_CONFIG_HOME/btd/config.json` (`~/.config/btd/config.json`); every
field has a flag, and `--save` writes the flags you pass to it:

```sh
btd --save --no-bottom-up --sudo-bin run0
```

`--debug` prints every command and URL btd runs, and why it ran dnf5
instead of answering itself.

## Benchmarks

| Command | dnf5 | btd | btd 1.0.1 | btd vs dnf5 | Memory, dnf5 | Memory, btd |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Search | 2240 ms | 100 ms | 150 ms | 22.3x faster | 138 MiB | 79 MiB |
| Info | 2644 ms | 88 ms | 161 ms | 30.0x faster | 138 MiB | 70 MiB |
| List installed | 266 ms | 19 ms | 279 ms | 13.8x faster | 49 MiB | 18 MiB |
| Provides a file | 2401 ms | 100 ms | 2625 ms | 24.0x faster | 155 MiB | 71 MiB |
| Install, nothing to do | 1841 ms | 58 ms | 110 ms | 32.0x faster | 154 MiB | 70 MiB |
| Autoremove, nothing to do | 405 ms | 43 ms | 72 ms | 9.4x faster | 49 MiB | 18 MiB |

**How these were measured.** `uv run btd-bench --runs 7` in a Fedora
container, as root: Fedora 45, dnf5 5.4.10, on an Intel i5-8265U under
WSL2. btd 1.0.1 is the last release written in Go. The tools take turns
and each command runs once untimed first, so every cache is warm; the
table shows medians and the peak memory. The search also queries Copr; the
benchmark points it at a closed port because Copr's API takes 10-17 s on
Copr's side and dnf5 has nothing to compare it with.

The machine was busy with other work at the time, which slows dnf5 down
more than btd: expect faster times and smaller ratios on an idle one. The
gain over btd 1.0.1, about 1.6 times on what both answer themselves, held
from one measurement to the next.

To reproduce, on Fedora:

```sh
cmake -G Ninja -B build && cmake --build build
sudo uv run btd-bench         # without root, only the queries
```

CI runs the same benchmark on every pull request and writes the table to
the job summary. Its code is in [`benchmark/`](benchmark/).

### Where the time goes

Before answering anything, dnf5 loads almost 70 shared libraries, rpm's
macros and its plugins, checks every repository's metadata, and loads
the whole rpmdb plus each repository's cache, with its advisories and
groups, into memory. Only then does it look at the packages.

btd starts in about a millisecond, with two libraries. It reads the
configuration, maps the cache files and parses them in parallel, and
decodes only what the query needs: name, version, arch and vendor for every
package, everything else for the packages that matched. The biggest file,
Fedora's, is 31 MB with 75,855 packages; one thread expands its strings
while another walks its packages, both 8 bytes at a time. From the rpmdb it
reads the small index tables, and of each package only the pages with the
fields the query shows.

Transactions load libdnf5, so they start like dnf5 does. They are still
faster because btd leaves out the groups and advisories when the command is
not about them.

## How it works

| You run | btd does |
|---|---|
| `btd -s term`, `btd term` | searches package names in dnf5's cache and Copr at once, then lets you pick |
| `btd info spec...`, `btd list` | answers from dnf5's cache, printing exactly what dnf5 prints |
| `btd -i pkg` | checks the cache for a provider, else Copr; says so when everything is already installed; otherwise runs a libdnf5 transaction |
| `btd autoremove`, `-a` | works out which dependencies nothing needs anymore, and only starts a transaction when there are some |
| `btd`, `-u`, `-r`, `swap`... | runs a libdnf5 transaction |
| any other dnf5 command | hands it to dnf5 as is |

- **One history, one state.** btd's transactions are recorded where dnf5's
  are, with the reason of every package, so both can be used on the same
  system, and either can undo what the other did.
- **It asks before changing anything**, showing the packages, the sizes and
  what gets replaced. `-y` answers yes, `--assumeno` answers no.
- **The same protections as dnf5.** Protected packages and the running
  kernel stay, packages must be signed when the repository says so, a new
  key is only trusted if you say yes, and the transaction is tested before
  it runs.
- **Copr is btd's AUR.** btd builds nothing: Copr projects ship ready
  RPMs, and btd enables them with `dnf copr enable`.
- **Official repositories first.** `btd install foo` uses the enabled
  repositories when anything provides `foo` (names, versions such as
  `foo-1.2`, and capabilities such as `pkgconfig(gtk4)`); only then does it
  search Copr.
- **Enabling a Copr project asks first, defaulting to no.** Once enabled,
  a third-party repository can replace any package on upgrades.
- **`-y` never picks a Copr project.** It answers yes/no questions; to
  install from Copr unattended, name the project: `owner/project/pkg`.
- **Copr results** are projects built for this system's chroot
  (`fedora-<release>-<arch>`), ranked by exact name, then name containing
  the term. Copr's search API takes 10-17s, so it runs alongside the
  repository search.
- **Privileges**: queries run as you. For a transaction, btd runs itself
  again as root, with `BTD_SUDO` or `sudo_bin`, falling back to sudo, run0,
  doas and pkexec. An install or autoremove with nothing to do needs no
  elevation at all.

### Reading dnf5's cache

Whenever dnf5 refreshes a repository, it stores the parsed metadata as a
binary cache file, `/var/cache/libdnf5/<repo>-<hash>/solv/<repo>.solv`
(users get their own copy under `~/.cache/libdnf5`). btd reads those
files, the rpmdb and dnf5's system state, and uses them only when they
are exactly what dnf5 would use:

| What | Where | Rule |
|---|---|---|
| main options | `/usr/share/dnf5/libdnf.conf.d/*.conf`, `/etc/dnf/libdnf5.conf.d/*.conf`, `/etc/dnf/dnf.conf` | drop-ins sorted by file name (`/etc` hides a file of the same name in `/usr`), then dnf.conf |
| repositories | `/etc/yum.repos.d`, `/etc/distro.repos.d`, `/usr/share/dnf5/repos.d`, plus `repos.override.d` | the first definition of an id wins; overrides apply to the ids matching their glob |
| variables | `/usr/share/dnf5/vars.d`, `/etc/dnf/vars`, `DNF_VAR_*`, arch, releasever from the rpmdb | later sources win; releasever is the version of the installed package providing `system-release(releasever)` |
| cache directory | `<id>-` + 8 bytes of SHA-256 of the metalink, mirrorlist or first baseurl | the directory must exist |
| freshness | the primary file's age against `metadata_expire`, the `attrs/expired` marker, the .repo file's age | an expired cache is refreshed first |
| solv file | its userdata holds SHA-256 of `"H000"` + repomd.xml | it must match the current repomd.xml |
| installed packages | `/usr/lib/sysimage/rpm/rpmdb.sqlite` | read directly, never while rpm is writing to it |
| install reasons, origins | `/usr/lib/sysimage/libdnf5/packages.toml`, `nevras.toml`, `groups.toml` | read directly; a missing file goes to dnf5 |

**When btd runs dnf5 instead.** Any doubt means dnf5 answers:

- a repository cache is missing, expired or does not match its repomd.xml
  (searches and installs refresh it through libdnf5 instead);
- the configuration excludes or includes packages, uses modules,
  versionlock, an installroot or another cache directory;
- the rpmdb has an unflushed write-ahead log (rpm is writing to it);
- `info` and `list` get options other than `--installed`, `--available` and
  `--upgrades`, or specs dnf5 could read as `name.arch`, `name-version` or
  a NEVRA glob;
- `provides` gets a comparison, a glob, or a file that is not a program or
  under `/etc`, the only ones in the cache;
- a transaction gets an option btd does not know, or `/usr` is read-only,
  as on image-based systems;
- btd was built for another version of libdnf5.

**Same answers as dnf5.** Every query resolves specs, filters packages and
prints like dnf5 does: the same column widths, sizes, `\xNN` escaping in
the C locale, wrapping and colors on a terminal, and labels from dnf5's own
translation catalogs, so they come out in your language. CI runs both on
the same queries and compares every byte, including `btd list` with its
77,000 lines.

## Autoremove

`btd autoremove` (or `btd -a`) removes the packages that were installed
as dependencies and that nothing needs anymore, like `dnf5 autoremove`.
btd works out that list itself, from the rpmdb and dnf5's install
reasons: when there is nothing to remove it prints "Nothing to do." right
away, without loading libdnf5 or asking for a password. When there is
something to remove, a transaction does it, showing the packages and
asking first.

```sh
btd autoremove           # or: btd -a
btd -a -y                # remove without asking
btd --debug autoremove   # also list what is no longer needed
btd mark dependency foo  # let autoremove take foo once nothing needs it
```

**What "no longer needed" means.** dnf5 records why each package was
installed (`/usr/lib/sysimage/libdnf5/packages.toml`): User, Group (it
came with a comps group), External User (installed outside dnf5, e.g.
with `rpm -i`), Dependency or Weak Dependency. The first three are the
packages installed on purpose. A package is needed when one of them
depends on it, directly or through other needed packages; autoremove
removes the Dependency and Weak Dependency packages that are not.

How btd decides, with rich dependencies and Supplements, is on
[its own page](docs/autoremove.md).

## Architecture

```mermaid
flowchart LR
    cli["btd<br/>cli, search, install,<br/>queries, transact"]
    sack["sack, deps<br/>search, list, info,<br/>provides, unneeded"]
    conf["dnfconf<br/>options, variables,<br/>repositories"]
    solv["solv<br/>cache reader"]
    rpmdb["rpmdb, sqlite<br/>database reader"]
    copr["copr<br/>Copr API"]
    bridge["btd-dnf.so<br/>bridge.cpp"]
    dnf5[("dnf5")]
    lib[("libdnf5")]
    cache[("/var/cache/libdnf5")]
    db[("rpmdb.sqlite<br/>libdnf5 state")]

    cli --> sack
    cli --> copr
    cli -- "transactions,<br/>loaded when needed" --> bridge --> lib
    cli -- "everything else" --> dnf5
    sack --> conf
    sack --> solv --> cache
    sack --> rpmdb --> db
    lib -. writes .-> cache
    lib -. writes .-> db
```

| Folder | Role |
|---|---|
| `btd/main.c` | the entry point |
| `btd/cli/` | flags, the command table and what goes to dnf5 (`cli.c`); the search menu and where a package comes from (`search.c`, `install.c`); `info`, `list`, `check-upgrade`, `provides`, `leaves` and `repo list` (`queries.c`); transaction options (`transact.c`) |
| `btd/copr/`, `btd/menu/` | the Copr API; numbered results and the answers that pick them |
| `btd/output/` | dnf5's table layouts (`output.c`), the table of changes and its questions (`plan.c`), the progress (`progress.c`) |
| `btd/sack/` | dnf5's configuration, cache checks and package queries (`sack.c`, `dnfconf.c`), rpm version comparison (`evr.c`), and the dependency graph behind `autoremove` and `leaves` (`deps.c`) |
| `btd/solv/` | reader for dnf5's .solv cache files (format versions 8 and 9), all bounds checked |
| `btd/rpmdb/` | the installed packages: rpm headers read from the rpmdb |
| `btd/settings/`, `btd/i18n/`, `btd/run/` | `config.json`, translations, running programs and elevating |
| `lib/` | generic code, nothing btd-specific: `util` (containers and strings), `sha256`, `sqlite` (a read-only table reader), and `bridge` (libdnf5 behind a C interface, as a module of its own) |
| `includes/` | the headers of all of the above |

btd is C17. The one exception is [`lib/bridge/bridge.cpp`](lib/bridge/bridge.cpp):
libdnf5 only has a C++ API, so a thin file turns it into the C interface of
[`bridge.h`](includes/bridge.h). It is built as `btd-dnf.so` and loaded
only for transactions, which keeps C++ and libdnf5 out of every query.
libcurl is loaded the same way, only to talk to Copr.

## Development

The build uses CMake, the tests and the benchmark are Python run by
[uv](https://docs.astral.sh/uv/):

```sh
./scripts/deps.sh --build && sudo dnf install clang-tools-extra uv
cmake -G Ninja -B build && cmake --build build
uv run pytest tests/unit tests/compat     # or: ctest --test-dir build
cmake --build build --target format       # clang-format, with .clang-format
uv run ruff check . && uv run mypy
docker build -t btd . && docker run --rm -it btd   # Fedora box with btd
```

| Tests | What they check |
|---|---|
| `tests/unit` | the C functions, called from Python: against known values, random input, and SQLite, rpm and dnf5 as references |
| `tests/compat` | btd and dnf5 run on the same queries, which must print the same |
| `tests/system` | real transactions with packages built on the spot; they change the system, so they only run in a container |

What needs Fedora, root or a container is skipped elsewhere. `tests/native`
has the C entry points that make internals callable, `harness/` the typed
tools the tests and the benchmark share, and `benchmark/` the benchmark
(`btd-bench`) and the chart above.

`-DBTD_SANITIZE=address,undefined` builds with the sanitizers. CI
([`.github/workflows/ci.yml`](.github/workflows/ci.yml)) runs on pull
requests and pushes to main:

| Job | Runs |
|---|---|
| lint | clang-format, ruff, mypy in strict mode |
| test | in a Fedora container as root: every test, the benchmark, and the autoremove comparison again after changing install reasons |
| sanitizers | the unit tests with the address and undefined behavior sanitizers |

## Translations

`po/btd.pot` is the template; regenerate it after changing messages
(the build rules are in [`cmake/Translations.cmake`](cmake/Translations.cmake)):

```sh
cmake --build build --target pot
msgmerge -U po/pt_BR.po po/btd.pot   # per language
```

The shipped translations were machine-made and keep every format directive
(`%s`, `%1$s`); native speakers are welcome to review them. Tables and the
messages btd shares with dnf5 use dnf5's own catalogs.
