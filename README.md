<div align="center">

# Better Than DNF

**An RPM package manager for Fedora, written in C.**<br>
It does what dnf5 does, on the same system and with the same results,<br>
and answers queries **5 to 17 times faster**.

[![CI](https://github.com/bacteriafield/btd/actions/workflows/ci.yml/badge.svg)](https://github.com/bacteriafield/btd/actions/workflows/ci.yml)
[![Copr build status](https://copr.fedorainfracloud.org/coprs/bacteriafield/btd/package/btd/status_image/last_build.png)](https://copr.fedorainfracloud.org/coprs/bacteriafield/btd/package/btd/)
[![Release](https://img.shields.io/github/v/release/bacteriafield/btd)](https://github.com/bacteriafield/btd/releases/latest)
[![License: MIT](https://img.shields.io/github/license/bacteriafield/btd)](LICENSE)
[![Fedora 44/45](https://img.shields.io/badge/Fedora-only-51A2DA?logo=fedora&logoColor=white)](#install)
[![C17](https://img.shields.io/badge/C-17-A8B9CC?logo=c&logoColor=white)](#architecture)

[Install](#install) · [Usage](#usage) · [Benchmarks](#benchmarks) · [How it works](#how-it-works) · [Development](#development) · [Docs](docs/guide.md)

<img src="docs/benchmark.svg" width="840"
     alt="Bar chart of median time per command in a Fedora 44 container, dnf5 5.4.10, AMD Ryzen 5 5500. Search: btd 42 ms, dnf5 428 ms. Info: btd 30 ms, dnf5 433 ms. List installed: btd 9 ms, dnf5 70 ms. Provides a file: btd 35 ms, dnf5 563 ms. Install, nothing to do: btd 27 ms, dnf5 554 ms. Autoremove, nothing to do: btd 16 ms, dnf5 99 ms. Install, until it asks: btd 124 ms, dnf5 509 ms. Remove, until it asks: btd 17 ms, dnf5 68 ms.">

</div>

## Why btd

- ⚡ **Queries 5 to 17 times faster.** `search`, `info`, `list`,
  `provides` and installs with nothing to do are answered straight from
  dnf5's own cache, without starting dnf5.
- 🎯 **The same answers as dnf5.** Same columns, sizes, colors, wrapping and
  translations: CI runs both on the same queries and compares every byte.
- 🔁 **Real transactions.** Installs, upgrades, removals and undo are
  libdnf5 transactions, recorded in dnf5's own history.
- 📦 **The packages dnf5 finds.** Installs take names, versions,
  capabilities, programs, groups and files, from the repositories dnf5 has
  enabled.
- 🧹 **Autoremove that knows when to stop.** btd works out what nothing
  needs anymore itself, and only asks for a password when there is
  something to remove.
- 🪶 **Small and quick to start.** Two libraries, about a millisecond to
  start; libdnf5 is loaded only when something is going to change.

## Contents

- [Install](#install)
- [Usage](#usage)
- [Benchmarks](#benchmarks)
- [How it works](#how-it-works)
- [Autoremove](#autoremove)
- [Architecture](#architecture)
- [Development](#development)
- [Translations](#translations)
- [Contributing](#contributing)
- [License](#license)

## Install

> [!IMPORTANT]
> btd runs on **Fedora only**: it reads dnf5's cache and runs libdnf5
> transactions. Release binaries are built for **x86_64**; on other
> architectures, build from source.

### From the latest release

```sh
git clone https://github.com/bacteriafield/btd && cd btd
./scripts/install.sh          # or a given version: ./scripts/install.sh 0.0.1
```

Or in one line:

```sh
curl -fsSL https://raw.githubusercontent.com/bacteriafield/btd/main/scripts/install.sh | bash
```

`install.sh` first runs `scripts/deps.sh`, which installs what btd needs to
run: dnf5, dnf5-plugins, and json-c, which dnf5 already brings.

### From Copr

Once the Copr project is published:

```sh
sudo dnf copr enable bacteriafield/btd
sudo dnf install btd
```

### From source

```sh
./scripts/deps.sh --build            # adds cmake, a compiler and the headers
make PREFIX=/usr && sudo make install
```

<details>
<summary>The same with CMake directly</summary>

```sh
cmake -G Ninja -B build -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
sudo cmake --install build
```

</details>

The prefix is compiled into btd (it is where btd finds its libdnf5 module
and its translations), so it is chosen when building. `sudo make uninstall`
removes what `make install` installed.

## Usage

```sh
btd                           # upgrade the system
btd neovim                    # search, then pick numbers to install: 1 3 2-4
btd -s neovim                 # search only
btd -s rg                     # programs too: finds ripgrep
btd -i obs-studio -y          # install without asking
btd -u / btd -r <pkg>         # upgrade / remove
btd autoremove                # or -a: remove dependencies nothing needs anymore
btd history undo 42           # take back a transaction
```

### What btd runs, and how

| Answered from dnf5's cache | Run through libdnf5 | Left to dnf5 |
|---|---|---|
| `search`, `info`, `list`, `check-upgrade`, `provides`, `leaves`, `repo list`, and installs with nothing to do | `install`, `upgrade`, `remove`, `autoremove`, `downgrade`, `reinstall`, `distro-sync`, `swap`, `mark`, `group install\|remove\|upgrade`, `history undo\|redo\|rollback`, `makecache`, `clean` | everything else: `repoquery`, `advisory`, `offline`, `system-upgrade`, `builddep`..., and any option btd does not know |

### Transaction options

Transactions take dnf5's usual options:

`--best` `--no-best` `--allowerasing` `--skip-broken` `--skip-unavailable`
`--refresh` `--downloadonly` `--minimal` `--security` (and the other
advisory types) `--advisories=` `--repo=` `--enable-repo=`
`--disable-repo=` `--setopt=` `--releasever=` `--installroot=`

### Configuration

`btd --help` lists btd's own options. The configuration lives in
`$XDG_CONFIG_HOME/btd/config.json` (usually `~/.config/btd/config.json`).
Every field has a flag, and `--save` writes the flags you pass with it:

```sh
btd --save --no-bottom-up --sudo-bin run0
```

> [!TIP]
> `--debug` prints every command btd runs, and why it ran dnf5
> instead of answering itself.

## Benchmarks

| Command | dnf5 | btd | btd vs dnf5 | Memory, dnf5 | Memory, btd |
| --- | ---: | ---: | ---: | ---: | ---: |
| Search | 428 ms | 42 ms | **10.3x faster** | 163 MiB | 74 MiB |
| Info | 433 ms | 30 ms | **14.7x faster** | 161 MiB | 72 MiB |
| List installed | 70 ms | 9 ms | **8.1x faster** | 42 MiB | 18 MiB |
| Provides a file | 563 ms | 35 ms | **16.0x faster** | 173 MiB | 74 MiB |
| Install, nothing to do | 554 ms | 27 ms | **20.8x faster** | 175 MiB | 72 MiB |
| Autoremove, nothing to do | 99 ms | 16 ms | **6.2x faster** | 42 MiB | 18 MiB |
| Install, until it asks | 509 ms | 124 ms | **4.1x faster** | 175 MiB | 242 MiB |
| Remove, until it asks | 68 ms | 17 ms | **4.1x faster** | 42 MiB | 35 MiB |

Medians of 11 runs in a Fedora 44 container, with dnf5 5.4.10 on an AMD
Ryzen 5 5500, and the peak memory of any run. The chart and the table come
from the same runs. To plan an install, btd uses more memory than dnf5: it
has its own plan and libdnf5's at once.

<details>
<summary><b>How these were measured</b></summary>

<br>

`btd-bench --runs 11`, as root in a clean Fedora 44 container with 298
packages. The tools take turns and each command runs once untimed first, so
every cache is warm; the median keeps an occasional slow run from moving
the numbers.

- **Nothing to do**: installing a package that is there already, and
  removing unneeded packages when there are none.
- **Until it asks**: the time until `[y/N]` appears, which is answered with
  a no. Downloading and installing come after it and take as long as with
  dnf5, as libdnf5 does both.

A system with more packages changes the numbers most for `List installed`:
on a desktop with 2,654 of them, btd takes 80 ms and dnf5 362 ms.

</details>

<details>
<summary><b>Where the time goes</b></summary>

<br>

Before answering anything, dnf5 loads almost 70 shared libraries, rpm's
macros and its plugins, checks every repository's metadata, and loads the
whole rpmdb plus each repository's cache, with its advisories and groups,
into memory. Only then does it look at the packages.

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

</details>

To reproduce, on Fedora:

```sh
make bench                    # everything below; sudo for the transactions
make bench-queries            # search, info, list and provides
make bench-transactions       # install and remove, until they ask (sudo)
```

CI runs the same benchmark on every pull request and writes the table to
the job summary. Its code is in [`benchmark/`](benchmark/).

## How it works

| You run | btd does |
|---|---|
| `btd -s term`, `btd term` | searches package names and programs in dnf5's cache, then lets you pick |
| `btd info spec...`, `btd list` | answers from dnf5's cache, printing exactly what dnf5 prints |
| `btd -i pkg` | says so when everything is already installed; otherwise runs a libdnf5 transaction, which finds the packages |
| `btd autoremove`, `-a` | works out which dependencies nothing needs anymore, and only starts a transaction when there are some |
| `btd`, `-u`, `-r`, `swap`... | runs a libdnf5 transaction |
| any other dnf5 command | hands it to dnf5 as is |

### One system, two tools

- **One history, one state.** btd's transactions are recorded where dnf5's
  are, with the reason of every package, so both can be used on the same
  system, and either can undo what the other did.
- **It asks before changing anything**, showing the packages, the sizes and
  what gets replaced. `-y` answers yes, `--assumeno` answers no.
- **The same protections as dnf5.** Protected packages and the running
  kernel stay, packages must be signed when the repository says so, a new
  key is only trusted if you say yes, and the transaction is tested before
  it runs.
- **Privileges.** Queries run as you. For a transaction, btd runs itself
  again as root, with `BTD_SUDO` or `sudo_bin`, falling back to sudo, run0,
  doas and pkexec. An install or autoremove with nothing to do needs no
  elevation at all.

### Third-party repositories

btd uses the repositories dnf5 has enabled, and never enables one by
itself. To install from a [Copr](https://copr.fedorainfracloud.org)
project, enable it first; `btd copr` runs dnf5's own command:

```sh
btd copr enable owner/project
btd install pkg
```

### Reading dnf5's cache

Whenever dnf5 refreshes a repository, it stores the parsed metadata as a
binary cache file, `/var/cache/libdnf5/<repo>-<hash>/solv/<repo>.solv`
(users get their own copy under `~/.cache/libdnf5`). btd reads those
files, the rpmdb and dnf5's system state, and uses them only when they are
exactly what dnf5 would use.

<details>
<summary><b>What btd reads, and the rules it checks</b></summary>

<br>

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

</details>

<details>
<summary><b>When btd runs dnf5 instead</b></summary>

<br>

Any doubt means dnf5 answers:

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

</details>

### Same answers as dnf5

Every query resolves specs, filters packages and prints like dnf5 does:
the same column widths, sizes, `\xNN` escaping in the C locale, wrapping
and colors on a terminal, and labels from dnf5's own translation catalogs,
so they come out in your language. CI runs both on the same queries and
compares every byte, including `btd list` with its 77,000 lines.

More in [How it works](docs/how-it-works.md) and
[Transactions](docs/transactions.md).

## Autoremove

`btd autoremove` (or `btd -a`) removes the packages that were installed as
dependencies and that nothing needs anymore, like `dnf5 autoremove`. btd
works out that list itself, from the rpmdb and dnf5's install reasons: when
there is nothing to remove it prints "Nothing to do." right away, without
loading libdnf5 or asking for a password. When there is something to
remove, a transaction does it, showing the packages and asking first.

```sh
btd autoremove           # or: btd -a
btd -a -y                # remove without asking
btd --debug autoremove   # also list what is no longer needed
btd mark dependency foo  # let autoremove take foo once nothing needs it
```

**What "no longer needed" means.** dnf5 records why each package was
installed (`/usr/lib/sysimage/libdnf5/packages.toml`): User, Group (it came
with a comps group), External User (installed outside dnf5, e.g. with
`rpm -i`), Dependency or Weak Dependency. The first three are the packages
installed on purpose. A package is needed when one of them depends on it,
directly or through other needed packages; autoremove removes the
Dependency and Weak Dependency packages that are not.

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
    bridge["btd-dnf.so<br/>bridge.cpp"]
    planner["libbtd.so<br/>the first plan"]
    libsolv[("libsolv")]
    dnf5[("dnf5")]
    lib[("libdnf5")]
    cache[("/var/cache/libdnf5")]
    db[("rpmdb.sqlite<br/>libdnf5 state")]

    cli --> sack
    cli -- "transactions,<br/>loaded when needed" --> bridge --> lib
    cli -- "installs, removals,<br/>upgrades" --> planner --> libsolv
    planner --> sack
    cli -- "everything else" --> dnf5
    sack --> conf
    sack --> solv --> cache
    sack --> rpmdb --> db
    lib -. writes .-> cache
    lib -. writes .-> db
```

btd is C17. The one exception is [`lib/bridge/bridge.cpp`](lib/bridge/bridge.cpp):
libdnf5 only has a C++ API, so a thin file turns it into the C interface of
[`bridge.h`](includes/bridge.h). It is built as `btd-dnf.so` and loaded
only for transactions, which keeps C++ and libdnf5 out of every query.

`libbtd.so` is a module too, in C. It plans an install, a removal or an
upgrade while libdnf5 is still loading, so btd can ask sooner. libdnf5 still
carries out every transaction, and only its plan counts: see
[how it works](docs/how-it-works.md#the-first-plan).

<details>
<summary><b>Source layout</b></summary>

<br>

| Folder | Role |
|---|---|
| `btd/main.c` | the entry point |
| `btd/cli/` | flags, the command table and what goes to dnf5 (`cli.c`); the search menu (`search.c`); `install` and `autoremove` (`install.c`); `info`, `list`, `check-upgrade`, `provides`, `leaves` and `repo list` (`queries.c`); transaction options (`transact.c`) |
| `btd/menu/` | numbered results and the answers that pick them |
| `btd/output/` | dnf5's table layouts (`output.c`), the table of changes and its questions (`plan.c`), the progress (`progress.c`) |
| `btd/sack/` | dnf5's configuration, cache checks and package queries (`sack.c`, `dnfconf.c`), rpm version comparison (`evr.c`), and the dependency graph behind `autoremove` and `leaves` (`deps.c`) |
| `btd/solv/` | reader for dnf5's .solv cache files (format versions 8 and 9), all bounds checked |
| `btd/rpmdb/` | the installed packages: rpm headers read from the rpmdb |
| `btd/settings/`, `btd/i18n/`, `btd/run/` | `config.json`, translations, running programs and elevating |
| `lib/` | generic code, nothing btd-specific: `util` (containers and strings), `sha256`, `sqlite` (a read-only table reader); and two modules of their own: `bridge` (libdnf5 behind a C interface) and `libbtd` (plans transactions with libsolv: `installed.c` caches the installed packages, `universe.c` picks the packages in reach, `planner.c` solves) |
| `includes/` | the headers of all of the above |
| `tests/` | the tests, in Python; `tests/native/` has the C entry points that make internals callable from them |
| `testkit/` | the typed tools the tests and the benchmark share |
| `benchmark/` | the benchmark (`btd-bench`) and the chart above |
| `docs/` | the documentation site (VitePress) |

</details>

## Development

CMake builds btd; the tests and the benchmark are Python, run by
[uv](https://docs.astral.sh/uv/). The [`Makefile`](Makefile) puts every
step behind one command:

```sh
make deps        # build tools, clang-format, uv and the sanitizer runtimes (sudo)
make             # configure the first time, then build in ./build
make test        # unit and compat tests
make check       # lint and tests, as CI runs them
make help        # every target and variable
```

| Target | Does |
|---|---|
| `make`, `make build` | configures `./build` the first time, then builds btd, `btd-dnf.so`, `libbtd.so`, the translations and the test library |
| `make debug`, `make sanitize` | builds in `./build-debug` without optimizations, or in `./build-sanitize` with AddressSanitizer and UBSan |
| `make run ARGS="-s neovim"` | runs the btd just built |
| `make test`, `test-unit`, `test-compat` | runs the tests in parallel with pytest; `make ctest` runs them through CTest |
| `make test-system` | real transactions: they change the system, so they only run in a container |
| `make test-sanitize` | the unit tests under the sanitizers, as CI's sanitizers job |
| `make bench` | btd against dnf5, queries and transactions; `BENCH_ARGS="--runs 7"` passes options |
| `make lint`, `make format` | checks or rewrites the C (clang-format) and Python (ruff) style; lint also runs mypy |
| `make pot`, `make po-update` | collects the messages into `po/btd.pot`, then merges it into every language |
| `make install`, `make uninstall` | installs to the configured `PREFIX`, honoring `DESTDIR`, and removes it again |
| `make docs-dev`, `make docs-build` | serves or builds the documentation site (needs [bun](https://bun.sh)) |
| `make docker-run` | a Fedora shell with btd installed, from the [`Dockerfile`](Dockerfile) |
| `make clean`, `make distclean` | removes the compiled files, or every build directory and the tools' caches |

Variables go on the command line, such as `make BUILD_TYPE=Debug`,
`make PREFIX=/usr`, `make test PYTEST_ARGS="-k solv"` or
`make CMAKE_ARGS="-DBTD_VERSION=1.2.3"`. Passing a build option configures
`./build` again with it.

### Tests

| Suite | What it checks |
|---|---|
| `tests/unit` | the C functions, called from Python: against known values, random input, and SQLite, rpm and dnf5 as references |
| `tests/compat` | btd and dnf5 run on the same queries, which must print the same |
| `tests/system` | real transactions with packages built on the spot; they change the system, so they only run in a container |

What needs Fedora, root or a container is skipped elsewhere, saying why.

### Continuous integration

[`ci.yml`](.github/workflows/ci.yml) runs on pull requests and pushes to
main:

| Job | Runs | Locally |
|---|---|---|
| lint | clang-format, ruff, mypy in strict mode | `make lint` |
| test | in a Fedora container as root: every test, the benchmark, and the autoremove comparison again after changing install reasons | `make test-all bench` |
| sanitizers | the unit tests with the address and undefined behavior sanitizers | `make test-sanitize` |

Tags `v*` build the release archive, publish the GitHub release and submit
the package to Copr ([`build.yml`](.github/workflows/build.yml)).

## Translations

btd is translated into 26 languages, one `po/<lang>.po` each, and
`po/btd.pot` is the template they start from; after changing
messages, regenerate it and bring every language up to date (the build
rules are in [`cmake/Translations.cmake`](cmake/Translations.cmake)):

```sh
make pot && make po-update
```

> [!NOTE]
> The shipped translations were machine-made and keep every format
> directive (`%s`, `%1$s`). Native speakers are welcome to review them.
> Tables and the messages btd shares with dnf5 use dnf5's own catalogs.

## Contributing

Bug reports, ideas and pull requests are welcome. Read
[how to contribute](.github/HOW-TO-CONTRIBUTE.md) and the
[code of conduct](.github/CODE-OF-CONDUCT.md) first, and report
vulnerabilities as [SECURITY.md](SECURITY.md) describes.

## License

btd is released under the [MIT License](LICENSE).
