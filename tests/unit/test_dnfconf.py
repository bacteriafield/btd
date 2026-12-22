"""dnf5's configuration: ini files, variables, durations and cache names."""

import ctypes
from pathlib import Path

import pytest

from btd_harness.native import Error, NativeError, OutI64, OutPointer, Pointer, bind, check


@bind
def ut_conf_new() -> Pointer: ...


@bind
def ut_conf_var(conf: Pointer, name: bytes, value: bytes, /) -> None: ...


@bind
def ut_ini_dump(path: bytes, out: OutPointer, /) -> Error: ...


@bind
def ut_cache_name(conf: Pointer, repo: bytes, option: bytes, value: bytes, out: OutPointer, /) -> Error: ...


@bind
def dnfconf_substitute(conf: Pointer, text: bytes, out: OutPointer, /) -> Error: ...


@bind
def parse_seconds(text: bytes, out: OutI64, /) -> Error: ...


@pytest.fixture
def conf() -> Pointer:
    """Return a configuration that only has variables."""
    handle = ut_conf_new()
    ut_conf_var(handle, b"releasever", b"45")
    ut_conf_var(handle, b"basearch", b"x86_64")
    return handle


def ini(path: Path, content: str) -> str:
    path.write_text(content)
    out = ctypes.c_void_p()
    check(ut_ini_dump(str(path).encode(), out))
    return ctypes.string_at(out).decode()


def substitute(conf: Pointer, text: str) -> str:
    out = ctypes.c_void_p()
    check(dnfconf_substitute(conf, text.encode(), out))
    return ctypes.string_at(out).decode()


def test_ini(tmp_path: Path) -> None:
    content = """
# a comment
[fedora]
baseurl = https://a.example/
  https://b.example/

[updates]
; another one
name=Fedora = updates
"""
    want = "[fedora]baseurl=https://a.example/\nhttps://b.example/;[updates]name=Fedora = updates;"
    assert ini(tmp_path / "x.repo", content) == want


@pytest.mark.parametrize("content", ["key=before any section", "[open", "[main]\nno equals sign"])
def test_ini_rejects_what_dnf5_does(tmp_path: Path, content: str) -> None:
    with pytest.raises(NativeError, match="bad "):
        ini(tmp_path / "x.conf", content)


def test_a_missing_file_is_empty(tmp_path: Path) -> None:
    out = ctypes.c_void_p()
    check(ut_ini_dump(str(tmp_path / "none").encode(), out))
    assert ctypes.string_at(out) == b""


@pytest.mark.parametrize(
    ("text", "want"),
    [
        ("f$releasever/$basearch", "f45/x86_64"),
        ("${releasever}.${basearch}", "45.x86_64"),
        ("$unknown/$basearch", "$unknown/x86_64"),
        ("${unknown}!", "${unknown}!"),
        ("no variables", "no variables"),
    ],
)
def test_substitute(conf: Pointer, text: str, want: str) -> None:
    assert substitute(conf, text) == want


@pytest.mark.parametrize("text", ["${releasever:-44}", "${x:+y}", "${open", "100$"])
def test_substitute_leaves_the_rest_to_dnf5(conf: Pointer, text: str) -> None:
    with pytest.raises(NativeError, match="not supported"):
        substitute(conf, text)


def test_cache_name(conf: Pointer) -> None:
    """Check the directory dnf5 itself created for this repository on Fedora 45."""
    metalink = b"https://mirrors.fedoraproject.org/metalink?repo=fedora-$releasever&arch=${basearch}"
    out = ctypes.c_void_p()
    check(ut_cache_name(conf, b"fedora", b"metalink", metalink, out))
    assert ctypes.string_at(out) == b"fedora-cacf678974f18610"


@pytest.mark.parametrize(
    ("text", "want"),
    [("6h", 21600), ("7d", 604800), ("90", 90), ("1.5m", 90), ("never", -1), ("-1", -1), ("10S", 10)],
)
def test_parse_seconds(text: str, want: int) -> None:
    out = ctypes.c_int64()
    check(parse_seconds(text.encode(), out))
    assert out.value == want


@pytest.mark.parametrize("text", ["", "h", "5x", "-3", "1h2", "nan"])
def test_parse_seconds_rejects(text: str) -> None:
    with pytest.raises(NativeError, match="bad time"):
        check(parse_seconds(text.encode(), ctypes.c_int64()))
