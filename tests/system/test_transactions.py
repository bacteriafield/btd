"""Real transactions, with packages built for the occasion.

They run one after the other on the system itself, so only in a container:
``uv run pytest tests/system``.
"""

import re
from collections.abc import Iterator
from dataclasses import dataclass
from pathlib import Path

import pytest

from testkit.paths import build_dir
from testkit.process import Output, run
from testkit.rpmrepo import Package, Repository, SigningKey

pytestmark = [pytest.mark.fedora, pytest.mark.root, pytest.mark.changes_system]

PACKAGES = (
    Package(name="btdt-app", tags=(("Requires", "btdt-lib >= 1"), ("Recommends", "btdt-extra"))),
    Package(name="btdt-lib"),
    Package(name="btdt-extra"),
    Package(name="btdt-tool", program="btdt-run", tags=(("Provides", "btdt(tool) = 1.0"),)),
    Package(name="btdt-rival", tags=(("Conflicts", "btdt-tool"),)),
    Package(name="btdt-broken", tags=(("Requires", "nothing-provides-this"),)),
    Package(name="btdt-script", post="echo said by the script; exit 7"),
    Package(name="btdt-old"),
    Package(name="btdt-new", tags=(("Obsoletes", "btdt-old < 2"), ("Provides", "btdt-old = 2"))),
)


@dataclass(frozen=True, slots=True)
class System:
    """The running system, with the test repository enabled."""

    btd: str
    repo: Repository

    def run(self, command: str, *, answer: str = "") -> Output:
        """Run btd, answering its question with ``answer``."""
        env = {"BTD_LIBDIR": str(build_dir())}
        out = run([self.btd, "--debug", *command.split()], stdin=answer, env=env).without_noise()
        ran = [line for line in out.stderr.splitlines() if line.startswith("debug: dnf5 ")]
        assert not ran, f"btd left it to dnf5: {ran}"
        return out

    def yes(self, command: str) -> Output:
        """Run a btd command that has to work."""
        out = self.run(f"-y {command}")
        assert out.code == 0, out
        return out

    @staticmethod
    def installed() -> dict[str, str]:
        """Return the test packages installed, with their versions."""
        lines = run(["rpm", "-qa", "--qf", "%{NAME} %{VERSION}\n", "btdt-*"]).stdout.splitlines()
        return dict(line.split() for line in lines)

    @staticmethod
    def reason(package: str) -> str:
        """Return why dnf5 thinks a package is installed."""
        return run(["dnf5", "-q", "repoquery", "--installed", "--qf", "%{reason}", package]).stdout

    @staticmethod
    def last_transaction() -> int:
        """Return the id of the last transaction in dnf5's history."""
        return int(run(["dnf5", "-q", "history", "list"]).stdout.splitlines()[1].split()[0])


@pytest.fixture(scope="module")
def repo(tmp_path_factory: pytest.TempPathFactory) -> Iterator[Repository]:
    repository = Repository("btd-test", tmp_path_factory.mktemp("repo") / "rpms")
    repository.publish(PACKAGES)
    with repository.enabled():
        yield repository


@pytest.fixture
def system(btd: str, repo: Repository) -> Iterator[System]:
    yield System(btd, repo)
    if left := System.installed():
        run(["rpm", "-e", "--noscripts", *left])


def test_install_asks_first(system: System) -> None:
    out = system.run("install btdt-app", answer="n\n")
    assert out.code == 1
    assert re.search(r"^Installing:\n btdt-app +noarch 0:1.0-1 +btd-test", out.stdout, re.MULTILINE)
    assert "Installing dependencies:\n btdt-lib " in out.stdout
    assert "Installing weak dependencies:\n btdt-extra " in out.stdout
    assert "Installing:         3 packages" in out.stdout
    assert system.installed() == {}


def test_install_and_remove_with_dependencies(system: System) -> None:
    assert system.run("install btdt-app", answer="y\n").code == 0
    assert system.installed().keys() == {"btdt-app", "btdt-lib", "btdt-extra"}
    assert (system.reason("btdt-app"), system.reason("btdt-lib")) == ("User", "Dependency")

    out = system.yes("remove btdt-app")
    assert "Removing unused dependencies:" in out.stdout
    assert system.installed() == {}


def test_remove_takes_along_what_needs_it(system: System) -> None:
    system.yes("install btdt-app btdt-tool")
    out = system.yes("remove btdt-lib")
    assert "Removing dependent packages:\n btdt-app " in out.stdout
    assert system.installed().keys() == {"btdt-tool"}


def test_assumeno_changes_nothing(system: System) -> None:
    assert system.run("--assumeno install btdt-tool").code == 1
    assert system.installed() == {}


def test_download_only(system: System) -> None:
    system.yes("install --downloadonly btdt-tool")
    assert system.installed() == {}


def test_weak_dependencies_can_be_left_out(system: System) -> None:
    system.yes("install btdt-app --setopt=install_weak_deps=0")
    assert system.installed().keys() == {"btdt-app", "btdt-lib"}


def test_upgrade_downgrade_and_distro_sync(system: System) -> None:
    system.yes("install btdt-lib")
    system.repo.publish([Package(name="btdt-lib", version="2.0")])
    out = system.yes("upgrade btdt-lib")
    table = r"^Upgrading:\n btdt-lib .*0:2.0-1.*\n   replacing btdt-lib .*0:1.0-1"
    assert re.search(table, out.stdout, re.MULTILINE)
    assert system.installed() == {"btdt-lib": "2.0"}

    system.yes("downgrade btdt-lib")
    assert system.installed() == {"btdt-lib": "1.0"}
    system.yes("distro-sync btdt-lib")
    assert system.installed() == {"btdt-lib": "2.0"}
    system.yes("reinstall btdt-lib")
    assert "Nothing to do." in system.yes("upgrade btdt-lib").stdout


def test_swap_and_conflicts(system: System) -> None:
    system.yes("install btdt-tool")
    refused = system.run("-y install btdt-rival")
    assert refused.code == 1
    assert "conflicts with btdt-tool" in refused.stderr
    system.yes("swap btdt-tool btdt-rival")
    assert system.installed().keys() == {"btdt-rival"}
    system.yes("install --allowerasing btdt-tool")
    assert system.installed().keys() == {"btdt-tool"}


def test_obsoletes(system: System) -> None:
    run(["rpm", "-i", "--nosignature", str(next(system.repo.path.rglob("btdt-old-1.0-*.rpm")))])
    assert system.installed().keys() == {"btdt-old"}
    system.yes("upgrade btdt-old")
    assert system.installed().keys() == {"btdt-new"}


@pytest.mark.parametrize(
    "spec",
    [
        "btdt-tool-1.0",
        "btdt-tool.noarch",
        "btdt-tool-0:1.0-1.noarch",
        "btdt-too?",
        "btdt(tool)",
        "btdt-run",  # a program, like snap, which is in snapd
        "/usr/bin/btdt-run",
    ],
)
def test_install_finds_what_dnf5_finds(system: System, spec: str) -> None:
    system.yes(f"install {spec}")
    assert system.installed() == {"btdt-tool": "1.0"}


def test_install_from_a_repository_enabled_for_it(system: System) -> None:
    """Look for packages with the options given, not only in the enabled repositories."""
    disabled = system.repo.config.read_text(encoding="utf-8")
    system.repo.config.write_text(disabled + "enabled=0\n", encoding="utf-8")
    try:
        assert system.run("-y install btdt-tool").code == 1
        system.yes("install --enable-repo=btd-test btdt-tool")
    finally:
        system.repo.config.write_text(disabled, encoding="utf-8")
    assert system.installed() == {"btdt-tool": "1.0"}


def test_install_says_what_it_cannot_find(system: System) -> None:
    out = system.run("-y install btdt-nothing")
    assert out.code == 1
    assert "No match for argument: btdt-nothing" in out.stderr


def test_broken_dependencies_are_explained(system: System) -> None:
    out = system.run("-y install btdt-broken")
    assert out.code == 1
    assert "nothing provides nothing-provides-this needed by btdt-broken-1.0-1.noarch" in out.stderr


def test_protected_packages_stay(system: System) -> None:
    out = system.run("-y remove sudo")
    assert out.code == 1
    assert "protected" in out.stderr


def test_a_failing_script_is_reported(system: System) -> None:
    out = system.run("-y install btdt-script")
    assert re.search(r"^btdt-script-0:1.0-1.noarch: the %post\S* script failed$", out.stderr, re.MULTILINE)
    assert "said by the script" in out.stderr


def test_mark_and_autoremove(system: System) -> None:
    system.yes("install btdt-tool")
    assert "Nothing to do." in system.yes("autoremove").stdout
    system.yes("mark dependency btdt-tool")
    assert system.reason("btdt-tool") == "Dependency"
    system.yes("autoremove")
    assert system.installed() == {}


def test_history(system: System) -> None:
    before = system.last_transaction()
    system.yes("install btdt-tool")
    installed = system.last_transaction()
    assert installed == before + 1
    system.yes("install btdt-app")

    system.yes(f"history rollback {before}")
    assert system.installed() == {}
    system.yes(f"history redo {installed}")
    assert system.installed().keys() == {"btdt-tool"}
    system.yes(f"history undo {system.last_transaction()}")
    assert system.installed() == {}
    out = system.run("history undo 999999")
    assert (out.code, "no transaction with id 999999" in out.stderr) == (1, True)


def test_local_files(system: System) -> None:
    file = next(system.repo.path.rglob("btdt-tool-1.0-*.rpm"))
    system.yes(f"install {file}")
    assert system.installed() == {"btdt-tool": "1.0"}


def test_repositories_can_be_chosen(system: System) -> None:
    refused = system.run("-y install btdt-tool --disable-repo=btd-test")
    assert (refused.code, system.installed()) == (1, {})
    assert "no matching repository" in system.run("-y install btdt-tool --enable-repo=nope").stderr
    system.yes("install btdt-tool --repo=btd-test")
    assert system.installed().keys() == {"btdt-tool"}


def test_cache(system: System) -> None:
    system.yes("makecache --repo=btd-test")
    cached = Path("/var/cache/libdnf5")
    assert list(cached.glob("btd-test-*/repodata/repomd.xml"))
    system.yes("clean expire-cache")
    assert list(cached.glob("btd-test-*/attrs/expired"))


def test_what_btd_does_not_know_goes_to_dnf5(system: System) -> None:
    """Pass unknown options on instead of ignoring them."""
    out = run([system.btd, "--debug", "--assumeno", "install", "btdt-tool", "--no-allow-downgrade"])
    assert "debug: dnf5 install btdt-tool --no-allow-downgrade --assumeno" in out.stderr


# ---- Signed packages ----


@pytest.fixture(scope="module")
def key(tmp_path_factory: pytest.TempPathFactory) -> SigningKey:
    return SigningKey.create(tmp_path_factory.mktemp("key") / "gnupg")


@pytest.fixture(scope="module")
def signed(key: SigningKey, tmp_path_factory: pytest.TempPathFactory) -> Iterator[Repository]:
    repository = Repository("btd-signed", tmp_path_factory.mktemp("signed") / "rpms")
    repository.publish([Package(name="btdt-signed")], key=key)
    repository.publish([Package(name="btdt-unsigned")])
    with repository.enabled(key=key):
        yield repository


@pytest.fixture
def forget_key() -> Iterator[None]:
    """Leave the system trusting the keys it did before."""
    before = set(run(["rpmkeys", "--list"]).stdout.splitlines())
    yield
    for line in set(run(["rpmkeys", "--list"]).stdout.splitlines()) - before:
        run(["rpmkeys", "--delete", line.split()[0]])


@pytest.mark.usefixtures("signed", "forget_key")
def test_a_new_key_is_only_trusted_if_the_user_says_so(system: System) -> None:
    refused = system.run("install btdt-signed", answer="y\nn\n")
    assert refused.code == 1
    assert "btd test key" in refused.stderr
    assert system.installed() == {}
    assert system.run("install btdt-signed", answer="y\ny\n").code == 0
    assert system.installed().keys() == {"btdt-signed"}


@pytest.mark.usefixtures("signed", "forget_key")
def test_unsigned_packages_are_refused(system: System) -> None:
    out = system.run("-y install btdt-unsigned")
    assert out.code == 1
    assert "not signed" in out.stderr
    assert system.installed() == {}
