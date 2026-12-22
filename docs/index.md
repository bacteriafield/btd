---
# layout: home renders the hero and the feature cards from this frontmatter;
# the markdown below them shows up under the cards.
# https://vitepress.dev/reference/default-theme-home-page
layout: home

hero:
  name: btd
  text: Better Than DNF
  tagline: An RPM package manager for Fedora, written in C. One search over your repositories and Copr, libdnf5 transactions, and queries answered 5 to 17 times faster than dnf5, with the same results.
  actions:
    - theme: brand
      text: Get started
      link: /guide
    - theme: alt
      text: How it works
      link: /how-it-works
    - theme: alt
      text: GitHub
      link: https://github.com/bacteriafield/btd

features:
  - icon: ⚡
    title: 5 to 17 times faster than dnf5
    details: Search, info, list, provides and installs with nothing to do are answered from dnf5's own cache, without starting dnf5.
  - icon: 🎯
    title: Same answers as dnf5
    details: CI runs btd and dnf5 on the same queries and compares every byte, down to colors, wrapping and translations.
  - icon: 🔁
    title: Real transactions
    details: Install, upgrade, remove, downgrade, swap and undo run through libdnf5, with its history, protections and signature checks.
  - icon: 📦
    title: Copr is btd's AUR
    details: One search covers the enabled repositories and Copr. Installs enable the Copr project a package needs, after asking.
  - icon: 🧹
    title: Autoremove that knows when to stop
    details: btd autoremove works out what nothing needs anymore itself, and only asks for a password when there is something to remove.
  - icon: 🪶
    title: Small and quick to start
    details: C17, two libraries, about a millisecond to start. libdnf5 is loaded only when something is going to change.
  - icon: ↪️
    title: Drop-in for dnf
    details: Any command or option btd doesn't handle goes to dnf5 as is, so btd repoquery and btd system-upgrade just work.
---

## Quick start

```sh
curl -fsSL https://raw.githubusercontent.com/bacteriafield/btd/main/scripts/install.sh | bash

btd neovim          # search, then pick numbers to install: 1 3 2-4
btd info neovim     # what dnf5 info prints, from the cache
btd -i obs-studio   # install, falling back to Copr
btd autoremove      # remove dependencies nothing needs anymore
btd history undo 42 # take back a transaction
```
