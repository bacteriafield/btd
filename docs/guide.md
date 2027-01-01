# Guide

btd is an RPM package manager for Fedora that does what dnf5 does, on the
same system and with the same results, but answers queries
**5 to 17 times faster** by reading dnf5's own cache directly.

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
json-c, which dnf5 already brings); `install.sh` calls it first.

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
btd -s rg                     # programs too: finds ripgrep
btd -i obs-studio -y          # install without asking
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

`--debug` prints every command btd runs, and why it ran dnf5
instead of answering itself.

## Benchmarks

![Bar chart of median time per command in a Fedora 44 container, dnf5 5.4.10, AMD Ryzen 5 5500. Search: btd 42 ms, dnf5 428 ms. Info: btd 30 ms, dnf5 433 ms. List installed: btd 9 ms, dnf5 70 ms. Provides a file: btd 35 ms, dnf5 563 ms. Install, nothing to do: btd 27 ms, dnf5 554 ms. Autoremove, nothing to do: btd 16 ms, dnf5 99 ms. Install, until it asks: btd 124 ms, dnf5 509 ms. Remove, until it asks: btd 17 ms, dnf5 68 ms.](./benchmark.svg)

| Command | dnf5 | btd | btd vs dnf5 | Memory, dnf5 | Memory, btd |
| --- | ---: | ---: | ---: | ---: | ---: |
| Search | 428 ms | 42 ms | 10.3x faster | 163 MiB | 74 MiB |
| Info | 433 ms | 30 ms | 14.7x faster | 161 MiB | 72 MiB |
| List installed | 70 ms | 9 ms | 8.1x faster | 42 MiB | 18 MiB |
| Provides a file | 563 ms | 35 ms | 16.0x faster | 173 MiB | 74 MiB |
| Install, nothing to do | 554 ms | 27 ms | 20.8x faster | 175 MiB | 72 MiB |
| Autoremove, nothing to do | 99 ms | 16 ms | 6.2x faster | 42 MiB | 18 MiB |
| Install, until it asks | 509 ms | 124 ms | 4.1x faster | 175 MiB | 242 MiB |
| Remove, until it asks | 68 ms | 17 ms | 4.1x faster | 42 MiB | 35 MiB |

Medians of 11 runs in a Fedora 44 container, with dnf5 5.4.10 on an AMD
Ryzen 5 5500, and the peak memory of any run. The chart and the table come
from the same runs. To plan an install, btd uses more memory than dnf5: it
has its own plan and libdnf5's at once.

::: details How these were measured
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
:::

To reproduce, on Fedora:

```sh
make bench                    # everything below; sudo for the transactions
make bench-queries            # search, info, list and provides
make bench-transactions       # install and remove, until they ask (sudo)
```

Why it's faster is on [How it works](./how-it-works#where-the-time-goes).
