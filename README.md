# Better Than DNF

[![CI](https://github.com/bacteriafield/btd/actions/workflows/ci.yml/badge.svg)](https://github.com/bacteriafield/btd/actions/workflows/ci.yml)
[![Copr build status](https://copr.fedorainfracloud.org/coprs/bacteriafield/btd/package/btd/status_image/last_build.png)](https://copr.fedorainfracloud.org/coprs/bacteriafield/btd/package/btd/)
[![Release](https://img.shields.io/github/v/release/bacteriafield/btd)](https://github.com/bacteriafield/btd/releases/latest)

BTD (Better Than DNF) - An RPM helper

btd wraps dnf5 on Fedora: one search over the enabled repositories and
[Copr](https://copr.fedorainfracloud.org), installs that enable the Copr
project a package needs, queries answered about **9x faster than
dnf5**, with the same results, by reading dnf5's own cache directly, and
an autoremove that only starts dnf5 when there is something to remove.

<p align="center">
  <img src="docs/benchmark.svg" width="760"
       alt="Bar chart of time per command. Search: btd 84 ms, dnf5 718 ms. Info: btd 75 ms, dnf5 682 ms. Install with nothing to do: btd 78 ms, dnf5 841 ms.">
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

`scripts/deps.sh` installs what btd needs to run (dnf5 and dnf5-plugins);
`install.sh` calls it first.

From source:

```sh
./scripts/deps.sh --build     # adds golang, make and gettext
make PREFIX=/usr && sudo make install PREFIX=/usr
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
btd                           # upgrade the system (dnf upgrade)
btd neovim                    # search, then pick numbers to install: 1 3 2-4
btd -s neovim                 # search only
btd info neovim               # dnf5 info, answered from the cache
btd -i obs-studio -y          # install, falling back to Copr
btd -i <owner/project/pkg>    # install pkg from that Copr project
btd -u / btd -r <pkg>         # upgrade / remove
btd autoremove                # or -a: remove dependencies nothing needs anymore
btd list --installed          # any other dnf5 command is passed through
```

`btd --help` lists every option. Config lives in
`$XDG_CONFIG_HOME/btd/config.json` (`~/.config/btd/config.json`); every
field has a flag, and `--save` writes the flags you pass to it:

```sh
btd --save --no-bottom-up --sudo-bin run0
```

`--debug` prints every command and URL btd runs, and why it ran dnf5
instead of answering from the cache.

## Benchmarks

| Command | dnf5 | btd 0.0.1 | btd | btd vs dnf5 |
|---|---:|---:|---:|---:|
| Search: `btd -s neovim`, `dnf5 search neovim` | 718 ms | 692 ms | **84 ms** | 8.5x faster |
| Info: `btd info neovim`, `dnf5 info neovim` | 682 ms | 676 ms | **75 ms** | 9.1x faster |
| Install, nothing to do: `btd -i bash`, `dnf5 install bash` | 841 ms | 1,599 ms | **78 ms** | 10.8x faster |

Peak memory (max RSS) drops too: dnf5 uses 128 MB for search and info and
144 MB for the install; btd uses 80 MB for any of them.

`btd autoremove` with nothing to remove, measured later the same way:

| System | dnf5 | btd | btd vs dnf5 |
|---|---:|---:|---:|
| Fedora 45 container with Go installed, 182 packages | 128 ms | **32 ms** | 4.0x faster |
| the same with development tools added, 817 packages | 373 ms | **72 ms** | 5.2x faster |

btd 0.0.1 is the previous release, which ran `dnf5 repoquery` for its
searches and handed `info` and installs to dnf5, so it could only be as
fast as dnf5, or twice as slow for an install (a provides check, then
the install).

**How these were measured.** `go test -bench . -benchtime 10x -count 3
-short ./benchmark`, the code behind `make docker-bench`, in one
fedora:latest container (Fedora 45, dnf5 5.4.6) on an
Intel i5-8265U under WSL2, for btd 0.0.1 and this version back to back.
Each command runs once untimed first, so dnf5's cache is warm. The table
shows medians: of 6 runs of 10 for dnf5, of 3 runs of 10 for each btd.
The search also queries Copr; the benchmark points it at a closed port
because Copr's API takes 10-17 s on Copr's side and dnf5 has nothing to
compare it with (`btd+copr`, skipped by `-short`).

To reproduce:

```sh
make docker-bench BENCHFLAGS=-short   # any machine with Docker
make bench BENCHFLAGS=-short          # on Fedora; install and autoremove need root
```

CI runs the same benchmarks on every pull request and writes the table to
the job summary.

### Where the time goes

Before answering anything, dnf5 loads almost 70 shared libraries, rpm's
macros and its plugins, checks every repository's metadata, and loads
the whole rpmdb plus each repository's solv cache, with its updateinfo
and comps extensions, into memory. Only then does it look at the
packages.

btd is a static Go binary that starts in about 6 ms. It reads the
configuration (2 ms), maps the solv files and parses them in parallel
(about 60 ms, nearly all of it Fedora's 31 MB file with 75,855 packages),
and decodes only what the query needs: name, version, arch and vendor
for every package, everything else for the packages that matched. From
the rpmdb it reads the small index tables and the headers of the
packages it needs, not the whole database.

## How it works

| You run | btd does |
|---|---|
| `btd -s term`, `btd term` | searches package names in dnf5's cache and Copr at once, then lets you pick |
| `btd info spec...` | answers from dnf5's cache, printing exactly what `dnf5 info` prints |
| `btd -i pkg` | checks the cache for a provider, else Copr; skips dnf5 when everything is already installed; otherwise runs `dnf5 install` |
| `btd autoremove`, `-a` | works out which dependencies nothing needs anymore; says "Nothing to do." itself when there are none, otherwise runs `dnf5 autoremove` |
| `btd`, `-u`, `-r` | runs `dnf5 upgrade` / `remove` |
| any other dnf5 command | hands it to dnf5 as is |

- **Reads come from dnf5's own cache, writes go through dnf5.** btd never
  changes the system itself: installs, upgrades and removals are dnf5
  transactions. btd never kills dnf; Ctrl+C reaches dnf from the terminal
  and btd keeps dnf's exit code.
- **Copr is btd's AUR.** btd builds nothing: Copr projects ship ready
  RPMs, and btd enables them with `dnf copr enable`.
- **Official repositories first.** `btd install foo` uses the enabled
  repositories when anything provides `foo` (names and capabilities such
  as `pkgconfig(gtk4)`); only then does it search Copr.
- **Enabling a Copr project asks first, defaulting to no.** Once enabled,
  a third-party repository can replace any package on upgrades.
- **`-y` never picks a Copr project.** It answers yes/no questions; to
  install from Copr unattended, name the project: `owner/project/pkg`.
- **One transaction.** Copr projects are enabled first, then all targets
  go to a single `dnf install`.
- **Copr results** are projects built for this system's chroot
  (`fedora-<release>-<arch>`), ranked by exact name, then name containing
  the term. Copr's search API takes 10-17s, so it runs alongside the
  repository search.
- **Privileges**: only dnf transactions are elevated, with `BTD_SUDO`
  or `sudo_bin`, falling back to sudo, run0, doas and pkexec. A no-op
  install or autoremove needs no elevation at all.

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
| freshness | the primary file's age against `metadata_expire`, the `attrs/expired` marker, the .repo file's age | an expired cache goes to dnf5, which refreshes it |
| solv file | its userdata holds SHA-256 of `"H000"` + repomd.xml | it must match the current repomd.xml |
| installed packages | `/usr/lib/sysimage/rpm/rpmdb.sqlite` | read directly, never while rpm is writing to it |
| install reasons, origins | `/usr/lib/sysimage/libdnf5/packages.toml`, `nevras.toml`, `groups.toml` | read directly; a missing file goes to dnf5 |

**When btd runs dnf5 instead.** Any doubt means dnf5 answers, which also
refreshes the cache for the next time:

- a repository cache is missing, expired or does not match its repomd.xml;
- the configuration excludes or includes packages, uses modules,
  versionlock, an installroot or another cache directory;
- the rpmdb has an unflushed write-ahead log (rpm is writing to it);
- `info` gets options, or specs dnf5 could read as `name.arch`,
  `name-version` or a NEVRA glob; `install` gets options, globs, or
  packages that are not all installed with a recorded reason;
- `best=True` is set (Fedora ships `best=False`), since dnf5 would then
  upgrade an installed package on `install`;
- `autoremove` gets options, or finds packages to remove (see
  [autoremove](#autoremove)).

**Same answers as dnf5.** `btd info` resolves specs and filters packages
the way `dnf5 info` does (case-insensitive names, repository priority,
latest version, not older than the installed one) and prints dnf5's
table layout: the same column widths, sizes,
`\xNN` escaping in the C locale, wrapping and colors on a terminal, and
labels from dnf5's own translation catalogs, so they come out in your
language. The output was compared byte for byte with `dnf5 info` over
170,000 lines (`python3-*`, `lib*`, `glibc*`), and CI repeats the
comparison on every pull request (`benchmark/compat_test.go`).

## Autoremove

`btd autoremove` (or `btd -a`) removes the packages that were installed
as dependencies and that nothing needs anymore, like `dnf5 autoremove`.
btd works out that list itself, from the rpmdb and dnf5's install
reasons: when there is nothing to remove it prints "Nothing to do." right
away, without starting dnf5 or asking for a password. When there is
something to remove, dnf5 does the removal, showing the packages and
asking first.

```sh
btd autoremove           # or: btd -a
btd -a -y                # remove without asking
btd --debug autoremove   # also list what is no longer needed
btd autoremove --offline # options go to dnf5 as they are
```

**What "no longer needed" means.** dnf5 records why each package was
installed (`/usr/lib/sysimage/libdnf5/packages.toml`): User, Group (it
came with a comps group), External User (installed outside dnf5, e.g.
with `rpm -i`), Dependency or Weak Dependency. The first three are the
packages installed on purpose. A package is needed when one of them
depends on it, directly or through other needed packages; autoremove
removes the Dependency and Weak Dependency packages that are not. Change
a reason with `sudo dnf5 mark user <pkg>` or `sudo dnf5 mark dependency
<pkg>`.

**How btd decides.** It reads every installed package from the rpmdb and
builds a dependency graph. Starting from the packages installed on
purpose, it marks as needed everything they reach through:

- **Requires and Recommends**: every installed package providing the
  capability, whether a name, a versioned capability (compared like rpm:
  epoch first, a missing release matching any release) or a file such as
  `/bin/sh`, provided by the package that owns it;
- **rich dependencies** such as `(foo or bar)` or `(plugin if extra)`,
  turned into clauses of alternatives: every installed alternative of a
  clause the package does not satisfy itself is kept, and a condition
  like `if extra` holds while `extra` is installed;
- **Supplements**, the reverse weak dependency langpacks and plugins
  use: a package whose Supplements the needed packages satisfy becomes
  needed too.

It repeats until nothing new becomes needed; the installed packages left
unmarked are what autoremove removes. btd never removes anything itself,
and it only answers "nothing to remove" alone when that list is exactly
empty. With options, an unsupported configuration or packages to remove,
dnf5 runs.

**Tested against dnf5.** `pkg/sack/autoremove_test.go` checks the parser,
version matching and graph walk on a made-up system, and compares btd's
list with `dnf5 list --autoremove` on the machine it runs on; CI does so
on a fresh Fedora and again after installing packages with rich
dependencies and supplements and marking some as dependencies. It also
matched dnf5 with installed groups, packages installed with `rpm -i`,
and a system of 817 packages with 241 of them unneeded.
`benchmark/compat_test.go` checks the "Nothing to do." output is
dnf5's.

## Architecture

```mermaid
flowchart LR
    cli["btd CLI<br/>cmd.go, query.go, install.go,<br/>info.go, autoremove.go"]
    dnf["pkg/dnf<br/>runs dnf5,<br/>tries the cache first"]
    sack["pkg/sack<br/>dnf5 config, cache checks,<br/>search / info / install queries"]
    solv["pkg/solv<br/>.solv cache reader"]
    rpmdb["pkg/rpmdb<br/>SQLite + rpm header reader"]
    copr["pkg/copr<br/>Copr API"]
    dnf5[("dnf5")]
    cache[("/var/cache/libdnf5<br/>solv files")]
    db[("rpmdb.sqlite<br/>libdnf5 state")]

    cli --> dnf
    cli --> copr
    dnf -- "Native()" --> sack
    dnf -- "fallback, transactions" --> dnf5
    sack --> solv --> cache
    sack --> rpmdb --> db
    dnf5 -. writes .-> cache
```

| Package | Role |
|---|---|
| `main` | command line: flags, command dispatch, search menu, Copr fallback, `info` output, `autoremove` |
| `pkg/dnf` | runs dnf5 (queries as the user, transactions elevated); `Native()` loads the cache once, or returns nil so callers fall back to dnf5 |
| `pkg/sack` | reads dnf5's configuration and validates its caches, then answers `Search`, `Provided`, `Info`, `AlreadyInstalled` and `Unneeded` (autoremove's dependency graph); also rpm version comparison |
| `pkg/solv` | reader for dnf5's .solv cache files (format versions 8 and 9): string pool, relations, schemata, package records and compressed pages, all bounds checked |
| `pkg/rpmdb` | read-only SQLite table reader (b-trees, overflow pages, records) and rpm header parser, with each package's dependencies and file owners |
| `pkg/copr` | Copr API v3: project search for this system's chroot, package lists |
| `pkg/menu` | numbered result lists and selections like `1 3 2-4` |
| `pkg/settings` | `config.json`, defaults, privilege elevator |
| `benchmark` | benchmarks against dnf5 and the compatibility tests |

Everything is Go with one dependency (gotext, for translations) and no
cgo: btd links no C library, so releases stay a single static binary.

## Development

```sh
make test                         # go test ./...; dnf5-dependent tests skip outside Fedora
make docker-test                  # every test, in a Fedora container as root
make bench                        # btd against dnf5, on Fedora
make docker-bench                 # the same in a Fedora container
golangci-lint run                 # .golangci.yml
docker build -t btd . && docker run --rm -it btd   # Fedora box with btd
```

`BENCHFLAGS=-short` skips the Copr search. The install and autoremove
benchmarks and tests need root, so outside Fedora they run in the
container only.

CI ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)) runs on pull
requests and pushes to main:

| Job | Runs |
|---|---|
| lint | gofmt, go vet, golangci-lint |
| test | `go test -race ./...` on Ubuntu |
| fedora | in a fedora:latest container as root: every test, including the comparisons with dnf5, then the benchmarks, summarized in the job, then the autoremove comparison again after changing install reasons |

## Translations

`po/btd.pot` is the template; regenerate it after changing messages:

```sh
make pot
msgmerge -U po/pt_BR.po po/btd.pot   # per language
```

The shipped translations were machine-made and keep every format verb
(`%s`, `%[1]s`); native speakers are welcome to review them. The `info`
output and dnf5's messages that btd reproduces use dnf5's own catalogs.
