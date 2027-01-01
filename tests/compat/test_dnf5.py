"""btd answers queries from dnf5's cache instead of running dnf5.

These tests run both on the same queries: the answers must match, and btd
must not have run dnf5 to get its own.
"""

from dataclasses import dataclass

import pytest

from testkit.process import Output, run
from testkit.terminal import run_in_terminal

pytestmark = pytest.mark.fedora


@dataclass(frozen=True, slots=True)
class Query:
    """A command both programs answer, with btd's exit code for it."""

    command: str
    code: int = 0

    @property
    def args(self) -> list[str]:
        """The command's arguments."""
        return self.command.split()


QUERIES = (
    Query("info neovim"),
    Query("info bash"),
    Query("info neovim bash"),
    Query("info python3-neo*"),
    Query("info BASH"),
    Query("info nosuchpackage", code=1),
    Query("info neovim nosuchpackage"),
    Query("info glibc-langpack-n*"),  # not only ASCII descriptions
    Query("info --installed bash coreutils"),
    Query("info --available bash"),
    Query("list"),
    Query("list bash neovim"),
    Query("list bash nosuchpackage"),
    Query("list nosuchpackage", code=1),
    Query("list --installed"),
    Query("list --installed py*"),
    Query("list --available vim-*"),
    Query("list --available"),
    Query("provides bash neovim"),
    Query("provides pkgconfig(gtk4)"),
    Query("provides libc.so.6(GLIBC_2.38)(64bit)"),
    Query("provides /usr/bin/bash"),
    Query("provides /etc/passwd /usr/bin/vim"),
    Query("repo list"),
    Query("repo list --all"),
    Query("repo list --disabled"),
    Query("leaves"),
    Query("check-upgrade bash neovim"),
)


def answered_natively(btd: str, args: list[str]) -> None:
    """Fail if btd ran dnf5: with --debug it logs each command it runs, and why."""
    for line in run([btd, "--debug", *args]).stderr.splitlines():
        assert not line.startswith("debug: "), line


def both(btd: str, query: Query, env: dict[str, str] | None = None) -> tuple[Output, Output]:
    """Run a query with btd and dnf5, which would else wait for the tests running next to this one."""
    ours, theirs = (run([*tool, *query.args], env=env) for tool in ([btd], ["dnf5", "--skip-file-locks"]))
    return ours.without_noise(), theirs.without_noise()


@pytest.mark.parametrize("query", QUERIES, ids=lambda query: query.command)
def test_same_answer(btd: str, query: Query) -> None:
    answered_natively(btd, query.args)
    ours, theirs = both(btd, query)
    if query.command.startswith("provides"):  # dnf5 lists repositories in no fixed order
        assert sorted(ours.stdout.split("\n\n")) == sorted(theirs.stdout.split("\n\n"))
        assert (ours.stderr, ours.code) == (theirs.stderr, theirs.code)
    else:
        assert ours == theirs
    assert ours.code == query.code


def test_check_upgrade(btd: str) -> None:
    """Compare the whole system, whichever upgrades it has."""
    query = Query("check-upgrade")
    ours, theirs = both(btd, query)
    assert ours == theirs


@pytest.mark.parametrize("command", ["info glibc-langpack-nb", "info bash neovim"])
def test_same_answer_in_the_c_locale(btd: str, command: str) -> None:
    ours, theirs = both(btd, Query(command), env={"LC_ALL": "C"})
    assert ours == theirs


@pytest.mark.parametrize("command", ["info neovim", "list bash neovim", "provides bash"])
def test_same_answer_in_another_language(btd: str, command: str) -> None:
    ours, theirs = both(btd, Query(command), env={"LC_ALL": "pt_BR.UTF-8"})
    assert sorted(ours.stdout.split("\n\n")) == sorted(theirs.stdout.split("\n\n"))
    assert ours.code == theirs.code


@pytest.mark.parametrize("command", ["info bash neovim", "list bash curl neovim", "list --installed py*"])
@pytest.mark.parametrize("columns", [50, 100])
def test_same_answer_in_a_terminal(btd: str, command: str, columns: int) -> None:
    """Compare the colors, and the wrapping at the terminal's width."""
    ours = run_in_terminal([btd, *command.split()], columns)
    theirs = run_in_terminal(["dnf5", "-q", "--skip-file-locks", *command.split()], columns)
    assert ours.removeprefix("warning: avoid running btd as root\n") == theirs


@pytest.mark.parametrize("term", ["neovim", "gtk4", "python3-r*"])
def test_search_finds_every_name(btd: str, term: str) -> None:
    """List one entry per package name dnf5 repoquery finds."""
    args = ["search", term, "--no-bottom-up", "--single-line-results"]
    answered_natively(btd, args)
    # With these flags each result is one line: "1 [repo] name evr - summary".
    found = [line.split()[2] for line in run([btd, *args]).stdout.splitlines()]
    names = run(["dnf5", "-q", "repoquery", "--qf", "%{name}\n", f"*{term}*"]).stdout.split()
    assert sorted(found) == sorted(set(names))


@pytest.mark.parametrize(("program", "package"), [("rg", "ripgrep"), ("snap", "snapd")])
def test_search_puts_the_program_first(btd: str, program: str, package: str) -> None:
    args = ["search", program, "--no-bottom-up", "--single-line-results"]
    answered_natively(btd, args)
    first = run([btd, *args]).stdout.splitlines()[0]
    assert first.split()[2] == package
    assert first.endswith(f" ({program})")


@pytest.mark.parametrize(
    "command", ["repoquery bash", "list --extras", "info --recent", "provides *bin/bash"]
)
def test_the_rest_goes_to_dnf5(btd: str, command: str) -> None:
    ran = [
        line for line in run([btd, "--debug", *command.split()]).stderr.splitlines() if "debug: dnf5 " in line
    ]
    assert ran == [f"debug: dnf5 {command}"]


@pytest.mark.root
@pytest.mark.parametrize("targets", ["bash", "bash coreutils"])
def test_install_nothing_to_do(btd: str, targets: str) -> None:
    answered_natively(btd, ["install", *targets.split()])
    ours, theirs = both(btd, Query(f"install {targets}"))
    assert ours == theirs


@pytest.mark.root
def test_autoremove_nothing_to_do(btd: str) -> None:
    if run(["dnf5", "-q", "list", "--autoremove"]).stdout.strip():
        pytest.skip("this system has packages to autoremove")
    answered_natively(btd, ["autoremove"])
    ours, theirs = both(btd, Query("autoremove"))
    assert ours == theirs


def test_version_and_help(btd: str) -> None:
    assert run([btd, "--version"]).stdout.startswith("btd v")
    assert run([btd, "--help"]).stdout.startswith("usage: btd ")
    assert run([btd, "--sudo-bin"]).code == 1
