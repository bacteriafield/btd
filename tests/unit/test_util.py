"""The string-keyed hash map and the file helpers every module is built on."""

import ctypes
from pathlib import Path

from hypothesis import given
from hypothesis import strategies as st

from btd_harness.native import Pointer, bind


@bind
def ut_map_new() -> Pointer: ...


@bind
def ut_map_set(handle: Pointer, key: bytes, value: int, /) -> None: ...


@bind
def ut_map_get(handle: Pointer, key: bytes, missing: int, /) -> int: ...


@bind
def ut_split_join(text: bytes, separators: bytes, glue: bytes, /) -> bytes: ...


@bind
def in_path(program: bytes, /) -> bool: ...


@bind
def make_dirs(path: bytes, mode: int, /) -> bool: ...


keys = st.binary(max_size=12).filter(lambda key: 0 not in key)


@given(st.dictionaries(keys, st.integers(0, 2**31 - 1)), keys)
def test_map_behaves_like_a_dict(model: dict[bytes, int], other: bytes) -> None:
    handle = ut_map_new()
    for key, value in model.items():
        ut_map_set(handle, key, value)
    for key, value in model.items():
        assert ut_map_get(handle, key, -1) == value
    assert ut_map_get(handle, other, -1) == model.get(other, -1)


@given(st.text("ab, \n", max_size=30))
def test_split_drops_every_separator(text: str) -> None:
    want = text.replace(",", " ").replace("\n", " ").split()
    assert ut_split_join(text.encode(), b", \n", b"|").decode() == "|".join(want)


def test_in_path() -> None:
    assert in_path(b"sh")
    assert in_path(b"/bin/sh")
    assert not in_path(b"no-such-program")
    assert not in_path(b"")
    assert not in_path(b"/")


def test_make_dirs(tmp_path: Path) -> None:
    deep = tmp_path / "a" / "b" / "c"
    assert make_dirs(str(deep).encode(), 0o755)
    assert deep.is_dir()
    assert make_dirs(str(deep).encode(), 0o755), "an existing directory is fine"
    (tmp_path / "file").touch()
    assert not make_dirs(str(tmp_path / "file" / "x").encode(), 0o755)


def test_a_pointer_is_not_truncated() -> None:
    handle = ut_map_new()
    assert handle is not None
    assert ctypes.c_void_p(handle).value == handle
