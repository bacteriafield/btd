"""Menus, search ranking, settings and text output."""

import ctypes
import json
from pathlib import Path

import pytest
from hypothesis import given
from hypothesis import strategies as st

from btd_harness.native import U64, Error, NativeError, OutPointer, Size, bind, check


@bind
def ut_menu_parse(text: bytes, count: Size, out: OutPointer, /) -> Error: ...


@bind
def ut_menu_print(items: bytes, bottom_up: bool, single_line: bool, /) -> bytes: ...


@bind
def ut_explicit_copr(arg: bytes, /) -> bytes: ...


@bind
def ut_rank(names: bytes, query: bytes, /) -> bytes: ...


@bind
def ut_parse_results(text: bytes, /) -> bytes: ...


@bind
def ut_settings(path: bytes, save_to: bytes, out: OutPointer, /) -> Error: ...


@bind
def format_size(size: U64, /) -> bytes: ...


@bind
def format_size_short(size: U64, /) -> bytes: ...


@bind
def safe_text(text: bytes, utf8: bool, /) -> bytes: ...


def parse(text: str, count: int = 5) -> list[int]:
    out = ctypes.c_void_p()
    check(ut_menu_parse(text.encode(), count, out))
    return [int(index) for index in ctypes.string_at(out).split()]


@pytest.mark.parametrize(
    ("text", "want"), [("", []), ("1", [0]), ("1 3 2-4", [0, 2, 1, 3]), ("5,1  1\t2", [4, 0, 1])]
)
def test_selection(text: str, want: list[int]) -> None:
    assert parse(text) == want


@pytest.mark.parametrize("text", ["0", "6", "4-2", "a", "1-", "-1", "1-2-3", "99999999999999999999"])
def test_selection_rejects(text: str) -> None:
    with pytest.raises(NativeError, match=text):
        parse(text)


@given(st.lists(st.integers(1, 30), max_size=20))
def test_selection_keeps_order_without_duplicates(numbers: list[int]) -> None:
    assert parse(" ".join(map(str, numbers)), 30) == [number - 1 for number in dict.fromkeys(numbers)]


def test_menu() -> None:
    items = b"fedora|neovim|0.11-1|Vim-fork\ncopr:owner/nvim|||nightly"
    assert ut_menu_print(items, True, True) == (
        b"2 [copr:owner/nvim] - nightly\n1 [fedora] neovim 0.11-1 - Vim-fork\n"
    )
    assert ut_menu_print(items, False, False) == (
        b"1 [fedora] neovim 0.11-1\n    Vim-fork\n2 [copr:owner/nvim]\n    nightly\n"
    )


@pytest.mark.parametrize(
    ("arg", "want"),
    [
        ("owner/project/pkg", "pkg from owner/project"),
        ("@group/project/pkg", "pkg from @group/project"),
        ("/usr/bin/vim", ""),
        ("./a/b", ""),
        ("dir/sub/foo.rpm", ""),
        ("https://x.org/a.rpm", ""),
        ("owner/project", ""),
        ("owner//pkg", ""),
        ("owner/project/", ""),
        ("a/b/c/d", ""),
        ("vim", ""),
    ],
)
def test_explicit_copr(arg: str, want: str) -> None:
    assert ut_explicit_copr(arg.encode()).decode() == want


def test_rank_puts_exact_names_first() -> None:
    names = b"copr:zed-nightly\npython-zed\ncopr:tools\nZed\ncopr:zed"
    want = ["Zed", "copr:zed", "copr:zed-nightly", "python-zed", "copr:tools"]
    assert ut_rank(names, b"zed").decode().split() == want


def test_parse_results() -> None:
    lines = (
        b"glibc-devel\t2.43-4.fc44\tupdates\tObject files\n"
        b"glibc-devel\t2.43-4.fc44\tupdates\tObject files\n"
        b"broken line\n"
        b"vim-enhanced\t2:9.2-1.fc44\tupdates\tThe VIM editor\twith a tab\n"
    )
    assert ut_parse_results(lines) == (
        b"glibc-devel|2.43-4.fc44|updates|Object files\n"
        b"vim-enhanced|2:9.2-1.fc44|updates|The VIM editor\twith a tab\n"
    )


@pytest.mark.parametrize(
    ("size", "long", "short"),
    [
        (8655897, "8.3 MiB", "8 MiB"),
        (34748757, "33.1 MiB", "33 MiB"),
        (512, "512.0   B", "512 B"),
        (1000, "1.0 KiB", "1 KiB"),
        (0, "0.0   B", "0 B"),
    ],
)
def test_format_size(size: int, long: str, short: str) -> None:
    assert format_size(size).decode() == long
    assert format_size_short(size).decode() == short


@pytest.mark.parametrize(
    ("text", "utf8", "ascii_"),
    [
        ("Bokmål".encode(), "Bokmål".encode(), rb"Bokm\xc3\xa5l"),
        (b"a\tb", rb"a\x09b", rb"a\x09b"),
        (rb"C:\x", rb"C:\x5cx", rb"C:\x5cx"),
        (b"bad\xffbyte", rb"bad\xffbyte", rb"bad\xffbyte"),
        (b"c1\xc2\x85", rb"c1\xc2\x85", rb"c1\xc2\x85"),
    ],
)
def test_safe_text(text: bytes, utf8: bytes, ascii_: bytes) -> None:
    assert safe_text(text, True) == utf8
    assert safe_text(text, False) == ascii_


@given(st.binary(max_size=40).filter(lambda data: 0 not in data))
def test_safe_text_never_prints_controls(data: bytes) -> None:
    assert (
        safe_text(data, True).decode().isprintable()
        or max(data.decode(errors="ignore")) >= "\N{NO-BREAK SPACE}"
    )


def settings(path: Path, tmp_path: Path) -> tuple[str, dict[str, object]]:
    out = ctypes.c_void_p()
    saved = tmp_path / "new" / "btd" / "config.json"
    check(ut_settings(str(path).encode(), str(saved).encode(), out))
    return ctypes.string_at(out).decode(), json.loads(saved.read_text())


def test_settings(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.delenv("BTD_SUDO", raising=False)
    monkeypatch.setenv("HOME", "/home/x")
    path = tmp_path / "config.json"
    path.write_text('{"dnf_bin": "~/bin/dnf5", "sudo_bin": "doas", "sudo_flags": "-n", "bottom_up": false}')
    shown, saved = settings(path, tmp_path)
    assert shown == "/home/x/bin/dnf5|doas|-n|000"
    assert saved["dnf_bin"] == "/home/x/bin/dnf5"
    assert saved["copr_url"] == "https://copr.fedorainfracloud.org"
    assert saved["bottom_up"] is False


def test_settings_from_the_environment(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    """Drop the configured flags when BTD_SUDO names another tool."""
    monkeypatch.setenv("BTD_SUDO", "run0")
    path = tmp_path / "config.json"
    path.write_text('{"sudo_bin": "doas", "sudo_flags": "-n"}')
    assert settings(path, tmp_path)[0] == "dnf5|run0||100"


@pytest.mark.parametrize("content", ["", "{", "[]", '{"bottom_up": "yes"}'])
def test_bad_settings_fall_back_to_the_defaults(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, content: str
) -> None:
    monkeypatch.delenv("BTD_SUDO", raising=False)
    path = tmp_path / "config.json"
    path.write_text(content)
    assert settings(path, tmp_path)[0] == "dnf5|sudo||100"
