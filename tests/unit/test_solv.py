"""The .solv reader: decompression, dnf5's real cache, and corrupt input."""

import ctypes
import hashlib
import random
from enum import IntEnum
from functools import cache
from pathlib import Path
from typing import Final

import pytest
from hypothesis import given
from hypothesis import strategies as st

from btd_harness.native import U32, Error, NativeError, OutBuffer, OutPointer, Pointer, Size, bind, check

PAGE: Final = 1 << 15


class Attr(IntEnum):
    """The dependency attributes of ``enum solv_attr``."""

    PROVIDES = 17
    REQUIRES = 18


@bind
def ut_sha256(data: bytes, size: Size, chunk: Size, /) -> bytes: ...


@bind
def solv_decompress(data: bytes, size: Size, out: OutBuffer, cap: Size, /) -> int: ...


@bind
def solv_parse(data: bytes, size: Size, out: OutPointer, /) -> Error: ...


@bind
def ut_solv_count(file: Pointer, /) -> U32: ...


@bind
def ut_solv_incomplete(file: Pointer, /) -> U32: ...


@bind
def ut_solv_owners(file: Pointer, path: bytes, /) -> bytes: ...


@bind
def ut_solv_package(file: Pointer, index: U32, /) -> bytes: ...


@bind
def ut_solv_deps(file: Pointer, index: U32, attr: int, /) -> bytes: ...


@bind
def ut_solv_files(file: Pointer, index: U32, /) -> bytes: ...


def parse(data: bytes) -> Pointer:
    """Parse a .solv file; data has to outlive the result."""
    out = ctypes.c_void_p()
    check(solv_parse(data, len(data), out))
    return out.value


@given(st.binary(max_size=300), st.integers(1, 80))
def test_sha256(data: bytes, chunk: int) -> None:
    assert ut_sha256(data, len(data), chunk).decode() == hashlib.sha256(data).hexdigest()


def decompress(data: bytes) -> bytes | None:
    out = ctypes.create_string_buffer(PAGE)
    size = solv_decompress(data, len(data), out, PAGE)
    return out.raw[:size] if size >= 0 else None


def test_decompress() -> None:
    # "abc" as literals, then a reference 3 bytes back of length 6.
    assert decompress(b"abc\xe3\x02\x00") == b"abcabcabc"
    # A run of 4 literal bytes (100lllll holds the length minus one).
    assert decompress(b"\x83\xff\xfe\xfd\xfc") == b"\xff\xfe\xfd\xfc"


@pytest.mark.parametrize("data", [b"\xe3\x09\x00", b"\xe3", b"\x9fabc", b"\xf0", b"\xff\xff"])
def test_decompress_rejects_corrupt_data(data: bytes) -> None:
    assert decompress(data) is None


@given(st.binary(max_size=200))
def test_decompress_survives_anything(data: bytes) -> None:
    out = decompress(data)
    assert out is None or len(out) <= PAGE


@pytest.mark.parametrize("data", [b"", b"SOLV", b"nope" * 20, b"SOLV\x00\x00\x00\x07" + bytes(40)])
def test_parse_rejects_other_files(data: bytes) -> None:
    with pytest.raises(NativeError):
        parse(data)


@cache
def caches() -> dict[str, bytes]:
    """Read dnf5's cached main metadata, smallest repository first."""
    files = sorted(Path("/var/cache/libdnf5").glob("*/solv/*.solv"), key=lambda file: file.stat().st_size)
    return {file.stem: file.read_bytes() for file in files}


@pytest.mark.fedora
def test_every_cached_package_is_complete() -> None:
    assert caches(), "no cache: run dnf5 makecache"
    for data in caches().values():
        handle = parse(data)
        assert ut_solv_count(handle) > 0
        assert ut_solv_incomplete(handle) == ut_solv_count(handle)


@pytest.mark.fedora
def test_a_package_provides_itself() -> None:
    data = caches()["fedora"]
    handle = parse(data)
    for index in random.Random(0).sample(range(ut_solv_count(handle)), 500):
        name, evr, arch, *_ = ut_solv_package(handle, index).decode().split("|")
        provides = ut_solv_deps(handle, index, Attr.PROVIDES).decode().splitlines()
        if arch not in {"src", "nosrc"}:
            assert f"{name} = {evr}" in provides


@pytest.mark.fedora
def test_file_lists() -> None:
    data = caches()["fedora"]
    handle = parse(data)
    bash = next(i for i in range(ut_solv_count(handle)) if ut_solv_package(handle, i).startswith(b"bash|"))
    assert {"/usr/bin/bash", "/etc/skel/.bashrc"} <= set(ut_solv_files(handle, bash).decode().splitlines())
    assert ut_solv_owners(handle, b"/usr/bin/bash") == b"bash\n"
    assert ut_solv_owners(handle, b"/usr/bin/no-such-file") == b""
    assert ut_solv_owners(handle, b"/no/such/dir/bash") == b""


@pytest.mark.fedora
def test_corrupt_files_are_errors_not_crashes() -> None:
    """Flip bytes all over the smallest cache file and cut it short."""
    data = next(iter(caches().values()))
    rng = random.Random(0)
    for _ in range(2000):
        broken = bytearray(data)
        for _ in range(rng.randint(1, 4)):
            broken[rng.randrange(len(broken))] = rng.randrange(256)
        if rng.random() < 0.2:
            del broken[rng.randrange(len(broken)) :]
        try:
            handle = parse(kept := bytes(broken))
        except NativeError:
            continue
        for index in range(min(ut_solv_count(handle), 5)):
            ut_solv_package(handle, index)
            ut_solv_deps(handle, index, Attr.REQUIRES)
            ut_solv_files(handle, index)
        del kept
