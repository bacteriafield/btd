"""Fixtures and the rules for skipping tests this machine cannot run."""

import os
import shutil
from collections.abc import Iterator
from pathlib import Path
from typing import Final

import pytest
from hypothesis import settings

from btd_harness.paths import built

# In CI the machine is set up for every test, so a skipped one would hide a
# regression.
IN_CI: Final = os.environ.get("CI") == "true"


# Failures print the example to reproduce, so no database is kept.
settings.register_profile("btd", database=None, deadline=None)
settings.load_profile("btd")


def _missing(item: pytest.Item) -> Iterator[str]:
    """Yield what this machine lacks to run a test."""
    if item.get_closest_marker("fedora") and shutil.which("dnf5") is None:
        yield "dnf5 not found: btd runs on Fedora only"
    if item.get_closest_marker("root") and os.geteuid() != 0:
        yield "needs root"
    if item.get_closest_marker("changes_system") and not Path("/.dockerenv").exists() and not IN_CI:
        yield "changes the system's packages: only runs in a container"


def pytest_collection_modifyitems(items: list[pytest.Item]) -> None:
    """Skip the tests this machine cannot run, saying why."""
    for item in items:
        if reasons := list(_missing(item)):
            item.add_marker(pytest.mark.skip(reason="; ".join(reasons)))


@pytest.fixture(scope="session")
def btd() -> str:
    """Return the btd that was just built."""
    return str(built("btd"))
