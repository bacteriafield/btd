"""The dependency graph: rich dependencies, autoremove and leaves."""

import ctypes
from collections.abc import Iterable
from dataclasses import dataclass, field
from typing import Self

import pytest
from hypothesis import given
from hypothesis import strategies as st

from testkit.native import U32, Error, NativeError, OutPointer, Pointer, bind, check
from testkit.process import run


@bind
def ut_graph_new() -> Pointer: ...


@bind
def ut_graph_add(
    graph: Pointer, name: bytes, provides: bytes, needs: bytes, recommends: bytes, supplements: bytes, /
) -> Error: ...


@bind
def ut_graph_own(graph: Pointer, path: bytes, index: U32, /) -> None: ...


@bind
def ut_graph_unneeded(graph: Pointer, user: bytes, /) -> bytes: ...


@bind
def ut_graph_leaves(graph: Pointer, /) -> bytes: ...


@bind
def ut_parse_rich(text: bytes, /) -> bytes: ...


@bind
def ut_sort_installed(packages: bytes, /) -> bytes: ...


@bind
def ut_unneeded(out: OutPointer, /) -> Error: ...


@dataclass(frozen=True, slots=True)
class Pkg:
    """A made-up installed package."""

    name: str
    provides: tuple[str, ...] = ()
    needs: tuple[str, ...] = ()
    recommends: tuple[str, ...] = ()
    supplements: tuple[str, ...] = ()
    files: tuple[str, ...] = ()
    user: bool = False


@dataclass(slots=True)
class System:
    """A made-up system, with its graph on the C side."""

    packages: list[Pkg] = field(default_factory=list)
    handle: Pointer = field(default_factory=ut_graph_new)

    @classmethod
    def of(cls, packages: Iterable[Pkg]) -> Self:
        """Install packages on an empty system."""
        system = cls()
        for index, package in enumerate(packages):
            lists = (package.provides, package.needs, package.recommends, package.supplements)
            check(
                ut_graph_add(
                    system.handle, package.name.encode(), *("\n".join(deps).encode() for deps in lists)
                )
            )
            for path in package.files:
                ut_graph_own(system.handle, path.encode(), index)
            system.packages.append(package)
        return system

    def unneeded(self) -> set[str]:
        """Return the packages autoremove would remove."""
        user = "".join("01"[package.user] for package in self.packages)
        marks = ut_graph_unneeded(self.handle, user.encode()).decode()
        return {package.name for package, mark in zip(self.packages, marks, strict=True) if mark == "1"}

    def leaves(self) -> set[frozenset[str]]:
        """Return the groups of packages nothing else depends on."""
        groups = ut_graph_leaves(self.handle).decode().split()
        return {frozenset(self.packages[int(index)].name for index in group.split("+")) for group in groups}


@pytest.mark.parametrize(
    ("text", "want"),
    [
        ("(a or b)", "(a or b)"),
        ("(a and b and c)", "(a and (b and c))"),
        ("(pkgconfig(gtk4) >= 0:4.2 or libfoo)", "(pkgconfig(gtk4) >= 4.2 or libfoo)"),
        ("(a if b else c)", "(a if (b else c))"),
        ("((a or b) unless c)", "((a or b) unless c)"),
        ("(python3.14dist(foo) < 2 with py(bar))", "(python3.14dist(foo) < 2 with py(bar))"),
        ("(a or)", ""),
        ("(a and b or c)", ""),
        ("a or b", ""),
        ("(a", ""),
        ("()", ""),
        ("(a >= )", ""),
    ],
)
def test_parse_rich(text: str, want: str) -> None:
    assert ut_parse_rich(text.encode()).decode() == want


@given(st.text("ab ()<>=orifandelse", max_size=40))
def test_parse_rich_survives_anything(text: str) -> None:
    parsed = ut_parse_rich(text.encode()).decode()
    if parsed.startswith("("):
        assert ut_parse_rich(parsed.encode()).decode() == parsed


def system(*, extra_wanted: bool) -> System:
    """Build a system covering every kind of dependency."""
    return System.of(
        [
            Pkg(
                "app",
                needs=("lib >= 2", "/usr/bin/tool", "(plugin if extra)", "rpmlib(X) <= 1"),
                recommends=("weak",),
                user=True,
            ),
            Pkg("lib-new", provides=("lib = 2.0-1",), needs=("(libdep or nothing-provides-this)",)),
            Pkg("lib-old", provides=("lib = 1.0-1",)),
            Pkg("tool", files=("/usr/bin/tool",)),
            Pkg("plugin"),
            Pkg("extra", user=extra_wanted),
            Pkg("weak"),
            Pkg("langpack", supplements=("(app and langpacks-en)",)),
            Pkg("helper", supplements=("app",)),
            Pkg("orphan"),
            Pkg("libdep"),
        ]
    )


def test_unneeded() -> None:
    assert system(extra_wanted=True).unneeded() == {"lib-old", "langpack", "orphan"}


def test_a_condition_holds_while_the_package_is_installed() -> None:
    """Without extra, "(plugin if extra)" still keeps plugin until extra is gone."""
    assert system(extra_wanted=False).unneeded() == {"lib-old", "langpack", "orphan", "extra"}


@pytest.mark.parametrize(
    ("dependency", "kept"),
    [
        ("(a or b)", {"a", "b"}),
        ("(a and b)", {"a", "b"}),
        ("(a if b)", {"a"}),
        ("(a if missing)", set()),
        ("(a if missing else c)", {"c"}),
        ("(a if b else c)", {"a", "b", "c"}),
        ("(a unless b)", {"a"}),
        ("(a unless missing)", {"a"}),
        ("(a unless b else c)", {"a", "b", "c"}),
        ("(cap with a)", {"a"}),
        ("(cap without a)", {"b"}),
        ("((a or missing) and (b or c))", {"a", "b", "c"}),
    ],
)
def test_rich_dependencies_keep_their_alternatives(dependency: str, kept: set[str]) -> None:
    packages = [Pkg("root", needs=(dependency,), user=True), Pkg("a", ("cap",)), Pkg("b", ("cap",)), Pkg("c")]
    assert System.of(packages).unneeded() == {"a", "b", "c"} - kept


def test_split_provides_are_left_to_dnf5() -> None:
    with pytest.raises(NativeError, match="not supported"):
        System.of([Pkg("old", provides=("lib:/usr/lib/x",))])


@given(
    st.integers(1, 9).flatmap(
        lambda count: st.lists(
            st.tuples(st.sets(st.integers(0, count - 1), max_size=3), st.booleans()),
            min_size=count,
            max_size=count,
        )
    )
)
def test_unneeded_is_what_a_plain_search_does_not_reach(graph: list[tuple[set[int], bool]]) -> None:
    """Check random systems with plain requirements against a naive model."""
    reached = {index for index, (_, user) in enumerate(graph) if user}
    while (more := reached | {to for index in reached for to in graph[index][0]}) != reached:
        reached = more
    packages = [
        Pkg(f"p{index}", needs=tuple(f"p{to}" for to in needs), user=user)
        for index, (needs, user) in enumerate(graph)
    ]
    assert System.of(packages).unneeded() == {f"p{index}" for index in range(len(graph))} - {
        f"p{index}" for index in reached
    }


def test_leaves() -> None:
    packages = [
        Pkg("app", needs=("lib",)),
        Pkg("lib"),
        Pkg("ping", needs=("pong", "lib")),
        Pkg("pong", needs=("ping",)),
        Pkg("alone", needs=("alone",)),
        Pkg("libc", needs=("langpack",)),
        Pkg("portuguese", provides=("langpack",)),
        Pkg("spanish", provides=("langpack",)),
    ]
    want = {frozenset({"ping", "pong"})} | {
        frozenset({name}) for name in ("app", "alone", "libc", "portuguese", "spanish")
    }
    assert System.of(packages).leaves() == want


def test_installed_order_is_libsolvs() -> None:
    """By name, then rpmdb number, as dnf5 prints them: arch and version take no part."""
    packages = [
        "zlib:1-1:x86_64:5",
        "glibc-devel:2-1:i686:30",
        "glibc-devel:2-1:x86_64:20",
        "kernel:6.1-1:x86_64:40",
        "kernel:6.2-1:x86_64:10",
    ]
    assert ut_sort_installed(" ".join(packages).encode()).decode().split() == [
        "glibc-devel:2-1:x86_64:20",
        "glibc-devel:2-1:i686:30",
        "kernel:6.2-1:x86_64:10",
        "kernel:6.1-1:x86_64:40",
        "zlib:1-1:x86_64:5",
    ]


@pytest.mark.fedora
def test_unneeded_matches_dnf5() -> None:
    """Compare with the packages dnf5 lists for autoremove on this system."""
    out = ctypes.c_void_p()
    check(ut_unneeded(out))
    query = ["dnf5", "-q", "repoquery", "--installed", "--unneeded", "--qf", "%{full_nevra}\n"]
    want = {line.replace("-0:", "-", 1) for line in run(query).stdout.split()}
    assert set(ctypes.string_at(out).decode().split()) == want
