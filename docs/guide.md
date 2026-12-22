# Guide

btd is an RPM package manager for Fedora that does what dnf5 does, on the
same system and with the same results, but answers queries
**5 to 17 times faster** by reading dnf5's own cache directly. One
search covers the enabled repositories and
[Copr](https://copr.fedorainfracloud.org).

## Install

btd runs on Fedora only. Quick install, from the latest GitHub release
(x86_64):

```sh
curl -fsSL https://raw.githubusercontent.com/bacteriafield/btd/main/scripts/install.sh | bash
```

Or from a clone:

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
```

`btd --help` lists every option. [Transactions](./transactions) and
[Autoremove](./autoremove) have their own pages.

### Queries

These are answered from dnf5's cache, printing what dnf5 prints:

```sh
btd info neovim                       # or --installed, --available
btd list 'vim-*'                      # or --installed, --available, --upgrades
btd check-upgrade                     # exits with 100 when there are upgrades
btd provides 'pkgconfig(gtk4)'        # or a program: /usr/bin/vim
btd leaves                            # packages no other package needs
btd repo list --all
```

Any other dnf5 command, or an option btd does not know, goes to dnf5 as it
is: `btd repoquery --whatrequires jq` just works, at dnf5's speed.

### Configuration

Config lives in `$XDG_CONFIG_HOME/btd/config.json`
(`~/.config/btd/config.json`); every field has a flag, and `--save`
writes the flags you pass to it:

```sh
btd --save --no-bottom-up --sudo-bin run0
```

`--debug` prints every command and URL btd runs, and why it ran dnf5
instead of answering itself.

## Benchmarks

![Bar chart of median time per command on Fedora 44, dnf5 5.4.10, AMD Ryzen 5 5500. Search: btd 43 ms, dnf5 718 ms. Info: btd 42 ms, dnf5 726 ms. List installed: btd 72 ms, dnf5 362 ms. Provides a file: btd 63 ms, dnf5 740 ms.](./benchmark.svg)

| Command | dnf5 | btd | btd vs dnf5 | Memory, dnf5 | Memory, btd |
| --- | ---: | ---: | ---: | ---: | ---: |
| Search | 718 ms | 43 ms | 16.5x faster | 188 MiB | 82 MiB |
| Info | 726 ms | 42 ms | 17.4x faster | 188 MiB | 74 MiB |
| List installed | 362 ms | 72 ms | 5.1x faster | 112 MiB | 18 MiB |
| Provides a file | 740 ms | 63 ms | 11.7x faster | 196 MiB | 75 MiB |

::: details How these were measured
`uv run btd-bench --runs 7` as a regular user, which times the queries:
Fedora 44 (KDE Plasma) with 2,654 packages installed, dnf5 5.4.10, on an
AMD Ryzen 5 5500. The tools take turns and each command runs once untimed
first, so every cache is warm; the table shows medians and the peak memory,
and the chart comes from the same run. The search also queries Copr; the
benchmark points it at a closed port because Copr's API takes 10-17 s on
Copr's side and dnf5 has nothing to compare it with.

`List installed` gains the least: it is dnf5's fastest command here, and
btd's slowest, since it prints every one of the 2,654 installed packages.
Run as root, `btd-bench` also times an install and an autoremove that have
nothing to do.
:::

To reproduce, on Fedora:

```sh
make bench                    # times the queries, as in the table above
```

Why it's faster is on [How it works](./how-it-works#where-the-time-goes).
