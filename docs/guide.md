# Guide

btd is an RPM package manager for Fedora that does what dnf5 does, on the
same system and with the same results, but answers queries
**over 10x faster** by reading dnf5's own cache directly. One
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

![Bar chart of time per command. Search: btd 100 ms, dnf5 2,240 ms. Info: btd 88 ms, dnf5 2,644 ms. List installed: btd 19 ms, dnf5 266 ms. Provides a file: btd 100 ms, dnf5 2,401 ms. Install, nothing to do: btd 58 ms, dnf5 1,841 ms. Autoremove, nothing to do: btd 43 ms, dnf5 405 ms.](./benchmark.svg)

| Command | dnf5 | btd | btd 1.0.1 | btd vs dnf5 | Memory, dnf5 | Memory, btd |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Search | 2240 ms | 100 ms | 150 ms | 22.3x faster | 138 MiB | 79 MiB |
| Info | 2644 ms | 88 ms | 161 ms | 30.0x faster | 138 MiB | 70 MiB |
| List installed | 266 ms | 19 ms | 279 ms | 13.8x faster | 49 MiB | 18 MiB |
| Provides a file | 2401 ms | 100 ms | 2625 ms | 24.0x faster | 155 MiB | 71 MiB |
| Install, nothing to do | 1841 ms | 58 ms | 110 ms | 32.0x faster | 154 MiB | 70 MiB |
| Autoremove, nothing to do | 405 ms | 43 ms | 72 ms | 9.4x faster | 49 MiB | 18 MiB |

::: details How these were measured
`uv run btd-bench --runs 7` in a Fedora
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
:::

To reproduce, on Fedora:

```sh
cmake -G Ninja -B build && cmake --build build
sudo uv run btd-bench         # without root, only the queries
```

Why it's faster is on [How it works](./how-it-works#where-the-time-goes).
