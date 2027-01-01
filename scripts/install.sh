#!/usr/bin/env bash
# Installs btd from a GitHub release on Fedora, the latest unless a version is given.
#   scripts/install.sh [version]
#   curl -fsSL https://raw.githubusercontent.com/bacteriafield/btd/main/scripts/install.sh | bash
set -euo pipefail

repo=bacteriafield/btd

# Before anything is installed: there is no release to install elsewhere.
if [ "$(uname -m)" != x86_64 ]; then
    echo "btd releases are x86_64 only; build it from source: https://github.com/$repo#from-source" >&2
    exit 1
fi

# A btd from Copr belongs to rpm: copying files over it would leave rpm with
# a package whose files changed, until dnf upgrades them back.
if rpm -q btd >/dev/null 2>&1; then
    echo "btd is installed as a package ($(rpm -q btd)); upgrade it with: sudo dnf upgrade btd" >&2
    exit 1
fi

sudo=()
if [ "$EUID" -ne 0 ]; then
    sudo=(sudo)
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# deps.sh sits next to this script in a clone. Piped from curl, this script
# has no file and so no directory: then deps.sh comes from the same branch.
self=${BASH_SOURCE[0]:-}
if [ -n "$self" ] && [ -f "$(dirname "$(readlink -f "$self")")/deps.sh" ]; then
    deps=$(dirname "$(readlink -f "$self")")/deps.sh
else
    deps=$tmp/deps.sh
    curl -fsSL -o "$deps" "https://raw.githubusercontent.com/$repo/main/scripts/deps.sh"
fi
bash "$deps"

version=${1:-}
if [ -z "$version" ]; then
    # releases/latest redirects to .../releases/tag/v<version>; -I asks for
    # the redirect only, not the page.
    latest=$(curl -fsSIL -o /dev/null -w '%{url_effective}' "https://github.com/$repo/releases/latest")
    case $latest in
        */tag/v*) version=${latest##*/tag/v} ;;
        *) echo "no btd release found at https://github.com/$repo/releases" >&2; exit 1 ;;
    esac
fi
version=${version#v}

echo "Downloading btd $version..."
if ! curl -fL --progress-bar -o "$tmp/btd.tar.gz" \
    "https://github.com/$repo/releases/download/v$version/btd-$version-x86_64.tar.gz"; then
    echo "btd $version not found at https://github.com/$repo/releases" >&2
    exit 1
fi
tar -xzf "$tmp/btd.tar.gz" -C "$tmp"

# Copies file by file: extracting the archive over / would hand /, /usr and
# the other directories to the owner and mode stored in the archive.
"${sudo[@]}" install -Dm755 "$tmp/usr/bin/btd" /usr/bin/btd
for module in "$tmp"/usr/lib64/btd/*.so; do
    "${sudo[@]}" install -Dm755 "$module" "/usr/lib64/btd/${module##*/}"
done
(cd "$tmp" && find usr/share -type f) | while IFS= read -r file; do
    "${sudo[@]}" install -Dm644 "$tmp/$file" "/$file"
done

# The one just installed, not another btd earlier in PATH, such as a
# /usr/local/bin/btd from `make install`.
echo "Installed $(/usr/bin/btd --version)"
