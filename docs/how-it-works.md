# How it works

| You run | btd does |
|---|---|
| `btd -s term`, `btd term` | searches package names and programs in dnf5's cache, then lets you pick |
| `btd info`, `list`, `provides`, `check-upgrade`, `leaves` | answers from dnf5's cache and the rpmdb, printing exactly what dnf5 prints |
| `btd -i pkg` | says so when everything is already installed; otherwise runs a libdnf5 transaction, which finds the packages |
| `btd autoremove`, `-a` | works out which dependencies nothing needs anymore, and only starts a transaction when there are some |
| `btd`, `-u`, `-r`, `swap`, `history undo`... | runs a libdnf5 [transaction](./transactions) |
| any other dnf5 command | hands it to dnf5 as is |

btd never invents an answer: when anything is in doubt, dnf5 gives it.

## Where the time goes

Before answering anything, dnf5 loads almost 70 shared libraries, rpm's
macros and its plugins, checks every repository's metadata, and loads
the whole rpmdb plus each repository's cache, with its advisories and
groups, into memory. Only then does it look at the packages.

btd does less, and does it in parallel:

- **It starts in about a millisecond**, with two libraries. libdnf5 is
  loaded only by the commands that need it.
- **It decodes only what is asked for.** Name, version, arch and vendor are
  read for every package; summaries, sizes or dependencies only for the
  packages that match.
- **It uses every core.** Repositories load at the same time, and the
  biggest file, Fedora's 31 MB with 75,855 packages, is split in two: one
  thread expands the strings while another walks the packages, both 8 bytes
  at a time.
- **It reads little of the rpmdb.** A package's header is spread over many
  pages of the database; btd stops at the last one with a field the query
  shows.

Transactions load libdnf5, so they start like dnf5 does. They are still
faster because btd leaves out the groups and advisories when the command is
not about them.

## Reading dnf5's cache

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

::: tip When btd runs dnf5 instead
Any doubt means dnf5 answers:

- a repository cache is missing, expired or does not match its repomd.xml
  (searches and installs refresh it through libdnf5 instead);
- the configuration excludes or includes packages, uses modules,
  versionlock, an installroot or another cache directory;
- the rpmdb has an unflushed write-ahead log (rpm is writing to it);
- `info` and `list` get options other than `--installed`, `--available`
  and `--upgrades`, or specs dnf5 could read as `name.arch`,
  `name-version` or a NEVRA glob;
- `provides` gets a comparison, a glob, or a file that is not a program or
  under `/etc`, the only ones in the cache;
- a transaction gets an option btd does not know, or `/usr` is read-only;
- btd was built for another version of libdnf5.
:::

**Same answers as dnf5.** Every query resolves specs, filters packages and
prints like dnf5 does: the same column widths, sizes, `\xNN` escaping in
the C locale, wrapping and colors on a terminal, and labels from dnf5's own
translation catalogs, so they come out in your language. CI runs both on
the same queries and compares every byte, including `btd list` with its
77,000 lines.

## The first plan

libdnf5 takes around half a second to load everything and work out an
install. `libbtd` works it out in about a quarter of that, and btd asks
with its plan while libdnf5 goes on loading in another thread:

- **The installed packages** are read from the rpmdb again only after it
  changed. In between they come from `installed.solv`, in `/var/cache/btd`
  for root and `~/.cache/btd` otherwise. Deleting it is always safe.
- **The repositories** are read in parallel, and only the packages the
  transaction could reach go to libsolv, the solver libdnf5 uses too.

libdnf5 then decides. After a yes, btd compares both plans: the packages,
versions, repositories and reasons. When they are the same, the transaction
runs. When they are not, btd says so, shows libdnf5's plan and asks again.
Downloads, signature checks, rpm's own test and the history are libdnf5's.

It covers packages by name and upgrading everything. With `-y`, patterns,
groups, files, options that change the outcome, or any conflict, btd waits
for libdnf5's plan, as `--debug` tells.

## Architecture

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

btd is C17. The one exception is the bridge: libdnf5 only has a C++ API, so
one thin C++ file turns it into a C interface. It is built as a module,
`btd-dnf.so`, and loaded only for transactions, which keeps C++ and libdnf5
out of every query. If it cannot be loaded, btd runs dnf5.

## How it is tested

- **Unit tests** call the C functions from Python, against known values,
  random input and a reference: SQLite writes random databases for the
  reader, rpm orders random versions, dnf5 lists what is unneeded. Corrupt
  cache files must be errors, not crashes, and everything also runs with
  the address and undefined behavior sanitizers.
- **Compatibility tests** run btd and dnf5 on the same queries and fail on
  the first byte that differs, or if btd ran dnf5 to get its answer.
- **System tests** build small packages, signed and not, and install,
  upgrade, swap, undo and remove them for real in a container.
