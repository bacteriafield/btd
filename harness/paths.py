"""Where the build under test is."""

import os
from functools import cache
from pathlib import Path
from typing import Final

REPO: Final = Path(__file__).resolve().parents[1]


class BuildNotFoundError(FileNotFoundError):
    """btd has not been built where the harness looks for it."""

    def __init__(self, path: Path) -> None:
        """Say which file is missing and how to build it."""
        super().__init__(f"{path} not found: run `cmake -B build && cmake --build build` first")


@cache
def build_dir() -> Path:
    """Return the CMake build directory: ``$BTD_BUILD_DIR``, else ``build``."""
    return Path(os.environ.get("BTD_BUILD_DIR", REPO / "build")).resolve()


def built(name: str) -> Path:
    """Return a file of the build, which has to exist."""
    path = build_dir() / name
    if not path.is_file():
        raise BuildNotFoundError(path)
    return path
