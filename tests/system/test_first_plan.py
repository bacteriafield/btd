"""The plan btd shows first, for Fedora's own packages, is libdnf5's."""

import pytest

from testkit.paths import build_dir
from testkit.process import run

pytestmark = [pytest.mark.fedora, pytest.mark.root, pytest.mark.changes_system]

COMMANDS = (
    "install neovim",
    "install gimp libreoffice-writer",
    "install httpd mod_ssl",
    "install kernel",
    "install glibc.i686",  # not a name: for libdnf5
    "install steam-devices wine-core",
    "install plasma-desktop",
    "install docker-compose",
    "remove gcc",
    "remove glibc-devel",  # and what needs it
    "remove git-core",
    "remove python3",
    "upgrade",
)


@pytest.mark.parametrize("command", COMMANDS)
def test_same_plan(btd: str, command: str) -> None:
    env = {"BTD_LIBDIR": str(build_dir())}
    ours = run([btd, *command.split()], stdin="n\n", env=env).without_noise()
    theirs = run([btd, "--assumeno", *command.split()], env=env).without_noise()
    assert ours.stdout.partition("Is this ok?")[0] == theirs.stdout
    assert (ours.stderr, ours.code) == (theirs.stderr, theirs.code)
