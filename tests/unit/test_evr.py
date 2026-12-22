"""Version comparison: known cases, the laws of an ordering, and rpm's own answer."""

import shutil
from enum import IntFlag
from itertools import pairwise
from typing import Final

import pytest
from hypothesis import given
from hypothesis import strategies as st

from btd_harness.native import bind
from btd_harness.process import run


class Rel(IntFlag):
    """How a dependency compares versions."""

    GT = 1
    EQ = 2
    LT = 4


@bind
def evr_cmp(a: bytes, b: bytes, /) -> int: ...


@bind
def evr_match(pflags: int, pevr: bytes, flags: int, evr: bytes, /) -> bool: ...


def compare(a: str, b: str) -> int:
    return evr_cmp(a.encode(), b.encode())


# Oldest first.
ORDERED: Final = (
    "1.0~rc1-1",
    "1.0-1",
    "1.0-2",
    "1.0^git1-1",
    "1.0a-1",
    "1.0.1-1",
    "1.9-1",
    "1.10-1",
    "2.0-1.fc44",
    "2.0-1.fc45",
    "1:0.1-1",
)


@pytest.mark.parametrize(("older", "newer"), tuple(pairwise(ORDERED)))
def test_order(older: str, newer: str) -> None:
    assert compare(older, newer) == -1
    assert compare(newer, older) == 1


@pytest.mark.parametrize(
    ("a", "b"),
    [("0:1.0-1", "1.0-1"), ("2.0.01-1", "2.0.1-1"), ("1..0-1", "1.0-1"), ("5.3.15-2.fc45", "5.3.15-2.fc45")],
)
def test_equal(a: str, b: str) -> None:
    assert compare(a, b) == 0


versions = st.text("019ab.~^_", max_size=8)
rpm_versions = versions.filter(bool)  # rpm rejects an empty version


@given(versions, versions, versions)
def test_is_an_ordering(a: str, b: str, c: str) -> None:
    assert compare(a, a) == 0
    assert compare(a, b) == -compare(b, a)
    if compare(a, b) <= 0 and compare(b, c) <= 0 and "^" not in a + b + c and "~" not in a + b + c:
        assert compare(a, c) <= 0


@pytest.mark.fedora
@given(st.lists(st.tuples(rpm_versions, rpm_versions), min_size=100, max_size=100))
def test_agrees_with_rpm(pairs: list[tuple[str, str]]) -> None:
    """Ask rpm to compare many pairs at once through its Lua interpreter."""
    assert shutil.which("rpm")
    calls = ",".join(f'rpm.vercmp("{a}","{b}")' for a, b in pairs)
    out = run(["rpm", "--eval", f'%{{lua:print(table.concat({{{calls}}}," "))}}'])
    want = [int(answer) for answer in out.stdout.split()]
    assert [compare(a, b) for a, b in pairs] == want


@pytest.mark.parametrize(
    ("provided", "flags", "wanted", "satisfied"),
    [
        ("1.0-1", Rel.GT | Rel.EQ, "1.0", True),  # no release in the requirement matches any
        ("1.0-1", Rel.LT, "1.0", False),  # ... so 1.0-1 is not below 1.0
        ("1.0-1", Rel.GT | Rel.EQ, "1.0-2", False),
        ("2:1.0", Rel.GT | Rel.EQ, "1:5", True),  # epochs first
        ("1.0", Rel.EQ, "1:1.0", False),  # a missing epoch is 0
        ("0:1.0-1", Rel.EQ, "1.0-1", True),
        ("1.0^git1", Rel.GT | Rel.EQ, "1.0", True),
        ("4-", Rel.EQ, "4-1", True),  # an empty release is a missing one
    ],
)
def test_provide_satisfies(provided: str, flags: Rel, wanted: str, *, satisfied: bool) -> None:
    assert evr_match(Rel.EQ, provided.encode(), flags, wanted.encode()) is satisfied
