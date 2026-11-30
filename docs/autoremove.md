# Autoremove

`btd autoremove` (or `btd -a`) removes the packages that were installed
as dependencies and that nothing on the system needs anymore, like
`dnf5 autoremove`. btd works out that list itself, from the rpmdb and
dnf5's install reasons: when there is nothing to remove it says so
right away, without starting dnf5 and without asking for your password.
When there is something to remove, dnf5 does the removal, showing the
packages and asking first.

```sh
btd autoremove           # or: btd -a
btd -a -y                # remove without asking
btd --debug autoremove   # also list what is no longer needed, and why dnf5 runs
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

You can change a reason with dnf5, and the next `btd autoremove` takes
it into account:

```sh
sudo dnf5 mark user neovim         # keep neovim even if nothing needs it
sudo dnf5 mark dependency golang   # golang can go once nothing needs it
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

::: tip When btd hands over to dnf5
btd runs `dnf5 autoremove` instead of answering itself when:

- there are packages to remove: dnf5 shows them and asks before removing
  anything (`--debug` lists them first);
- options are given (`btd autoremove --offline`);
- the configuration uses something btd does not model (excludes, an
  installroot, another state directory), packages.toml is missing, it
  holds a reason btd does not know, or the rpmdb is being written to.

Elevation (sudo, run0...) is only asked for when dnf5 runs.
:::

## Safety

btd never removes a package itself: removals are dnf5 transactions,
which also keep protected packages such as dnf5 and the running kernel.
The only decision btd takes alone is "nothing to remove", and it takes
it only when its list of unneeded packages is exactly empty.

## Speed

Time for `autoremove` with nothing to remove, as root:

| System | dnf5 | btd |
|---|---:|---:|
| Fedora 45 container with Go installed, 182 packages | 128 ms | **32 ms** |
| the same with development tools added, 817 packages | 373 ms | **72 ms** |

Medians of `go test -bench Autoremove -benchtime 10x -count 3 ./benchmark`
(first row) and of 3 runs of 10 commands (second row), on an Intel
i5-8265U under WSL2. Most of btd's time goes into reading the rpmdb.

## How it is tested

- **Unit tests** (`pkg/sack/autoremove_test.go`) check the rich
  dependency parser, version matching, and the graph walk on a made-up
  system with versioned, file, conditional, recommended and supplemented
  dependencies.
- **Comparison with dnf5.** `TestUnneededMatchesDNF5` compares btd's
  list with `dnf5 list --autoremove` on the machine it runs on. CI runs it
  in a Fedora container on a fresh system, then again after installing
  packages with rich dependencies and supplements and marking some of
  them as dependencies. During development it also matched dnf5 with
  installed groups, packages installed with `rpm -i`, and a system of
  817 packages with 241 of them unneeded.
- **Same output as dnf5.** `TestAutoremoveNothingToDo` checks that
  `btd autoremove` prints exactly what `dnf5 autoremove` prints when
  there is nothing to remove, without running dnf5.
