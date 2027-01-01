"""Building small rpm repositories, so transactions can be tested without the network."""

import shutil
import subprocess
from collections.abc import Iterable, Iterator
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path
from textwrap import dedent
from typing import Final, Literal, Self

REPO_DIR: Final = Path("/etc/yum.repos.d")
OVERRIDES: Final = Path("/etc/dnf/repos.override.d")
CACHE: Final = Path("/var/cache/libdnf5")

type Tag = Literal[
    "Requires", "Recommends", "Conflicts", "Obsoletes", "Provides", "Supplements", "Requires(post)"
]


@dataclass(frozen=True, slots=True, kw_only=True)
class Package:
    """A package with nothing but a file of its own in it, and maybe a program."""

    name: str
    version: str = "1.0"
    tags: tuple[tuple[Tag, str], ...] = ()
    post: str = ""  # a script to run after installing it
    program: str = ""  # the name of a program in /usr/bin

    def spec(self) -> str:
        """Return the package's spec file."""
        tags = "\n".join(f"{tag}: {value}" for tag, value in self.tags)
        script = f"%post\n{self.post}\n" if self.post else ""
        head = f"""\
            Name: {self.name}
            Version: {self.version}
            Release: 1
            Summary: The {self.name} test package
            License: MIT
            BuildArch: noarch
            """
        program = f"/usr/bin/{self.program}" if self.program else ""
        make_program = f"install -D -m 755 /dev/null %{{buildroot}}{program}" if program else ""
        body = f"""\
            %description
            {self.name} {self.version} only exists while btd is tested.
            %install
            mkdir -p %{{buildroot}}/usr/share/btd-test
            echo {self.version} > %{{buildroot}}/usr/share/btd-test/{self.name}-{self.version}
            {make_program}
            %files
            /usr/share/btd-test/{self.name}-{self.version}
            {program}
            """
        return "\n".join((dedent(head) + tags, dedent(body), script))


def _run(*argv: str | Path, cwd: Path | None = None) -> str:
    """Run a build tool, showing what it said if it fails."""
    done = subprocess.run(argv, cwd=cwd, capture_output=True, text=True, check=False)
    if done.returncode:
        message = f"{argv[0]} failed:\n{done.stdout}{done.stderr}"
        raise RuntimeError(message)
    return done.stdout


@dataclass(frozen=True, slots=True)
class SigningKey:
    """An OpenPGP key only the tests trust."""

    home: Path
    user: str
    public: Path

    @classmethod
    def create(cls, home: Path, user: str = "btd test key <test@example.org>") -> Self:
        """Generate a key pair in a GnuPG home of its own."""
        home.mkdir(mode=0o700)
        gpg = ("gpg", "--homedir", home, "--batch", "--quiet")
        _run(*gpg, "--passphrase", "", "--quick-generate-key", user, "rsa3072", "sign", "never")
        public = home / "public.asc"
        public.write_text(_run(*gpg, "--armor", "--export", user), encoding="ascii")
        return cls(home, user, public)

    def sign(self, packages: Iterable[Path]) -> None:
        """Sign packages in place."""
        define = ("--define", f"_gpg_name {self.user}", "--define", f"_gpg_path {self.home}")
        _run("rpmsign", *define, "--addsign", *packages)


@dataclass(frozen=True, slots=True)
class Repository:
    """A repository in a directory, which btd and dnf5 can be pointed to."""

    id: str
    path: Path

    @property
    def config(self) -> Path:
        """Where its configuration is, while it is enabled."""
        return REPO_DIR / f"{self.id}.repo"

    def publish(self, packages: Iterable[Package], *, key: SigningKey | None = None) -> None:
        """Build packages, adding them to the ones already there."""
        self.path.mkdir(parents=True, exist_ok=True)
        for package in packages:
            spec = self.path / f"{package.name}-{package.version}.spec"
            spec.write_text(package.spec(), encoding="utf-8")
            define = ("--define", f"_topdir {self.path}/build", "--define", f"_rpmdir {self.path}")
            _run("rpmbuild", "-bb", "--quiet", *define, spec)
            if key:
                key.sign(self.path.rglob(f"{package.name}-{package.version}-*.rpm"))
        _run("createrepo_c", "--quiet", "--excludes", "build/*", self.path)
        for cached in CACHE.glob(f"{self.id}-*"):  # what dnf5 knew about it
            shutil.rmtree(cached)

    @contextmanager
    def enabled(self, *, key: SigningKey | None = None) -> Iterator[Self]:
        """Make it the system's only repository for a while.

        Without Fedora's, commands take no network and a fraction of the time.
        """
        options = {
            "name": f"btd tests ({self.id})",
            "baseurl": self.path.as_uri(),
            "gpgcheck": "1" if key else "0",
            "gpgkey": key.public.as_uri() if key else "",
        }
        lines = [f"[{self.id}]", *(f"{option}={value}" for option, value in options.items() if value)]
        self.config.write_text("\n".join(lines) + "\n", encoding="utf-8")
        override = OVERRIDES / f"{self.id}.repo"
        override.parent.mkdir(parents=True, exist_ok=True)
        override.write_text("[fedora*]\nenabled=0\n[updates*]\nenabled=0\n", encoding="utf-8")
        try:
            yield self
        finally:
            self.config.unlink()
            override.unlink()
