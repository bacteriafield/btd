# Autoremove

`btd autoremove` (or `btd -a`) removes the packages that were installed
as dependencies and that nothing on the system needs anymore, like
`dnf5 autoremove`. btd works out that list itself, from the rpmdb and
dnf5's install reasons: when there is nothing to remove it says so
right away, without loading libdnf5 and without asking for your password.
When there is something to remove, a [transaction](./transactions) does
it, showing the packages and asking first.

```sh
btd autoremove           # or: btd -a
btd -a -y                # remove without asking
btd --debug autoremove   # also list what is no longer needed
btd autoremove --offline # options go to dnf5 as they are
```

## What "no longer needed" means

dnf5 records why every package was installed, in
`/usr/lib/sysimage/libdnf5/packages.toml`:

| Reason | Set when | Kept by autoremove |
|---|---|---|
| User | you asked for the package | always |
| Group | it came with a comps group you installed | always |
| External User | it was installed outside dnf5, e.g. with `rpm -i` | always |
| Dependency | another package required it | only while needed |
| Weak Dependency | another package recommended it | only while needed |

The first three are the packages installed on purpose. A package is
**needed** when one of them depends on it, directly or through other
needed packages; autoremove removes the Dependency and Weak Dependency
packages that are not.

You can change a reason, and the next `btd autoremove` takes it into
account:

```sh
btd mark user neovim         # keep neovim even if nothing needs it
btd mark dependency golang   # golang can go once nothing needs it
```

## How btd decides

btd reads every installed package from the rpmdb and builds a graph of
who depends on whom. Starting from the packages installed on purpose, it
marks as needed everything they reach by following, from each needed
package:

- **Requires and Recommends.** Every installed package that provides
  the capability is needed: a package name, a versioned capability such
  as `libfoo.so.1()(64bit)` or `python3 >= 3.12` (compared the way rpm
  compares versions, epoch first, and a missing release matching any
  release), or a file path such as `/bin/sh`, provided by the package
  that owns the file.
- **Rich dependencies** such as `(foo or bar)`, `(plugin if extra)` or
  `(a and (b unless c))`. btd turns them into a list of clauses, each a
  set of alternatives, and keeps every installed alternative of the
  clauses the package does not satisfy by itself. A condition like
  `if extra` holds as long as `extra` is installed.
- **Supplements**, the reverse weak dependency langpacks and plugins
  use: a package whose Supplements can be satisfied by the needed
  packages becomes needed too, and its own dependencies are followed.

It repeats until nothing new becomes needed. The installed packages left
unmarked are what autoremove removes.

For example, with `golang` marked as a dependency, nothing installed on
purpose needs it anymore, so `golang` goes, and with it `golang-bin`,
`golang-src`, `gcc` and the other packages only `golang` needed, while
`glibc`, which `bash` needs, stays.

::: tip When dnf5 decides instead
btd runs `dnf5 autoremove` instead of deciding itself when:

- options are given (`btd autoremove --offline`);
- the configuration uses something btd does not model (excludes, an
  installroot, another state directory), packages.toml is missing, it
  holds a reason btd does not know, or the rpmdb is being written to.
:::

## Safety

The only decision btd takes alone is "nothing to remove", and it takes it
only when its list of unneeded packages is exactly empty. When there is
something to remove, libdnf5 works out the list again for the transaction,
and keeps protected packages such as dnf5 and the running kernel. Your
password is only asked for then.

## How it is tested

- **Unit tests** (`tests/unit/test_deps.py`) check the rich dependency
  parser, version matching, and the graph walk on made-up systems with
  versioned, file, conditional, recommended and supplemented dependencies,
  and on random ones against a plain search.
- **Comparison with dnf5.** btd's list is compared with the packages dnf5
  finds unneeded on the machine the tests run on. CI does it in a Fedora
  container on a fresh system, then again after installing packages with
  rich dependencies and supplements and marking some of them as
  dependencies.
- **Same output as dnf5.** `tests/compat` checks that `btd autoremove`
  prints exactly what `dnf5 autoremove` prints when there is nothing to
  remove, without running dnf5, and `tests/system` that it removes the
  right packages when there is.
