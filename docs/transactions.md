# Transactions

Whatever changes the system runs through libdnf5, the library dnf5 itself
is built on. btd works out what it can on its own, shows what would happen,
asks, and lets libdnf5 do it.

```sh
btd install neovim            # or -i, in
btd remove neovim             # or -r, rm
btd upgrade                   # or -u, up, or just: btd
btd downgrade neovim
btd reinstall neovim
btd distro-sync               # match the repositories, up or down
btd swap vim-minimal vim-enhanced
btd group install development-tools
```

## What it looks like

```
$ btd install tree cowsay
Package         Arch   Version         Repository      Size
Installing:
 cowsay         noarch 0:3.8.4-6.fc45  fedora      80.5 KiB
 tree           x86_64 0:2.3.1-2.fc45  fedora     120.9 KiB
Installing dependencies:
 perl-File-Find noarch 0:1.44-527.fc45 fedora      42.0 KiB

Transaction Summary:
 Installing:         3 packages

Total size of inbound packages is 145 KiB. Need to download 145 KiB.
After this operation, 243 KiB extra will be used (install 243 KiB, remove 0 B).
Is this ok? [y/N] y
[1/3] perl-File-Find-0:1.44-527.fc45.noarch  25 KiB
[2/3] tree-0:2.3.1-2.fc45.x86_64  66 KiB
[3/3] cowsay-0:3.8.4-6.fc45.noarch  54 KiB
[1/3] Installing perl-File-Find-1.44-527.fc45.noarch
[2/3] Installing cowsay-3.8.4-6.fc45.noarch
[3/3] Installing tree-2.3.1-2.fc45.x86_64
Complete!
```

`-y` answers yes and `--assumeno` answers no. When every package is
already installed btd says so by itself, without loading libdnf5 or asking
for a password.

## Where a package comes from

`btd install foo` looks in this order:

1. `owner/project/foo` is a Copr project and its package;
2. a path, a URL or an `.rpm` file is installed as it is;
3. an enabled repository has `foo`: a package name, a version such as
   `foo-1.2`, or a capability such as `pkgconfig(gtk4)`;
4. a Copr project you pick from a list.

Copr projects are third-party repositories that can replace any package on
upgrades once enabled, so btd asks before enabling one, defaulting to no,
and `-y` never picks one: name the project to install from Copr unattended.

## Options

| Option | Effect |
|---|---|
| `--best`, `--no-best` | insist on the latest versions, or accept older ones |
| `--allowerasing` | allow removing packages to solve conflicts |
| `--skip-broken`, `--skip-unavailable` | leave out what cannot be installed, or found |
| `--refresh` | check the repositories for new metadata first |
| `--downloadonly` | stop after downloading |
| `--minimal` | upgrade only to the first version that fixes something |
| `--security`, `--bugfix`, `--enhancement`, `--newpackage` | only upgrades with that kind of advisory |
| `--advisories=<id>` | only upgrades in that advisory |
| `--repo=`, `--enable-repo=`, `--disable-repo=` | choose repositories, by id or glob |
| `--setopt=<option>=<value>` | set a dnf5 option, or a repository's with `<repo>.<option>=<value>` |
| `--releasever=`, `--installroot=` | act on another release or another root directory |

With any other option btd runs `dnf5` with the whole command, so nothing
is silently ignored.

## Taking it back

btd's transactions go into dnf5's history, and the other way around:

```sh
btd history list
btd history undo 42       # the opposite of transaction 42
btd history redo 42       # the same again
btd history rollback 40   # back to how it was after transaction 40
```

Undoing an upgrade needs the old version to still be in a repository.

## Why a package is installed

dnf5 remembers whether you asked for a package or something needed it.
[Autoremove](./autoremove) goes by that, and `mark` changes it:

```sh
btd mark user neovim         # keep neovim even if nothing needs it
btd mark dependency golang   # golang can go once nothing needs it
```

## Safety

- **Nothing changes without asking.** Queries and the search run as you;
  only the transaction itself is elevated, with sudo, run0, doas or pkexec.
- **Protected packages stay.** Removing dnf5, sudo or the running kernel is
  refused, and so is anything that would take them along.
- **Signatures are checked** when the repository says so. A key btd has not
  seen is shown with its fingerprint and only trusted if you say yes.
- **It is tested first.** rpm runs the whole transaction once without
  writing anything, and only then for real.
- **One at a time.** btd and dnf5 use the same locks, so they wait for each
  other.

::: tip When dnf5 runs instead
On image-based systems, where `/usr` is read-only, and for `offline` and
`system-upgrade`, which need dnf5's own services at boot, btd hands the
command to dnf5.
:::
