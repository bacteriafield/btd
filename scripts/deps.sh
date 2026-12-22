#!/usr/bin/env bash
# Installs what btd needs to run on Fedora; --build adds what building it needs.
#   scripts/deps.sh [--build]
set -euo pipefail

build=false
case "$#:${1:-}" in
    0:) ;;
    1:--build) build=true ;;
    *) echo "usage: scripts/deps.sh [--build]" >&2; exit 2 ;;
esac

# shellcheck source=/dev/null
. /etc/os-release
if [ "${ID:-}" != fedora ]; then
    echo "btd only supports Fedora (this is ${PRETTY_NAME:-unknown})" >&2
    exit 1
fi

# On Silverblue, Kinoite and the other image-based editions /usr is
# read-only, and dnf cannot install anything outside a container.
if [ -e /run/ostree-booted ]; then
    echo "dnf cannot install packages on image-based Fedora (${PRETTY_NAME:-}):" \
        "run this inside a toolbox, or layer the packages with rpm-ostree install" >&2
    exit 1
fi

# dnf5-plugins ships `dnf copr`, which btd uses to enable Copr projects.
# libcurl is asked for by the library btd loads, not by package name:
# libcurl-minimal provides it too, and the two packages conflict.
pkgs=(dnf5 dnf5-plugins json-c 'libcurl.so.4()(64bit)')
if $build; then
    # CI's BUILD_DEPS (.github/workflows/ci.yml), plus make for the Makefile.
    pkgs+=(cmake gcc-c++ gettext json-c-devel libcurl-devel libdnf5-devel ninja-build make)
fi

sudo=()
if [ "$EUID" -ne 0 ]; then
    sudo=(sudo)
fi
"${sudo[@]}" dnf install -y "${pkgs[@]}"
