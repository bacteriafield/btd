"""Time btd against dnf5 doing the same job.

    uv run btd-bench                          # a table
    uv run btd-bench --format markdown        # for a README or a CI summary
    uv run btd-bench --also "btd 1.0.1=./old" # another btd, side by side
    uv run btd-bench --format json > runs.json
    uv run btd-bench --load runs.json --format svg # the same runs, as the chart

It needs Fedora with dnf5, and a warm metadata cache: each command runs once
untimed first. The tools take turns, so a busy moment of the machine slows all
of them down and not just the one running then.
"""

import argparse
import json
import os
import platform
import shutil
import statistics
import sys
from collections.abc import Callable, Iterable, Iterator, Mapping, Sequence
from dataclasses import asdict, dataclass, field
from enum import StrEnum
from functools import cached_property
from pathlib import Path
from typing import Final, NamedTuple, assert_never

from benchmark.chart import Bar, Group, render
from testkit.paths import build_dir, built
from testkit.process import Argv, Usage, measure, measure_question, run


class Format(StrEnum):
    """How to print the results."""

    TABLE = "table"
    MARKDOWN = "markdown"
    JSON = "json"
    SVG = "svg"


class Scenario(NamedTuple):
    """The same job, as arguments for btd and for dnf5."""

    name: str
    btd: Argv
    dnf5: Argv
    needs_root: bool = False
    asks: bool = False  # timed until the question, which is answered with a no


SCENARIOS: Final = (
    Scenario("Search", ("search", "neovim"), ("search", "neovim")),
    Scenario("Info", ("info", "neovim"), ("info", "neovim")),
    Scenario("List installed", ("list", "--installed"), ("list", "--installed")),
    Scenario("Provides a file", ("provides", "/usr/bin/vim"), ("provides", "/usr/bin/vim")),
    Scenario("Install, nothing to do", ("install", "bash"), ("install", "bash"), needs_root=True),
    Scenario("Autoremove, nothing to do", ("autoremove",), ("autoremove",), needs_root=True),
    Scenario("Install, until it asks", ("install", "htop"), ("install", "htop"), needs_root=True, asks=True),
    # CMake is there, as btd was just built.
    Scenario("Remove, until it asks", ("remove", "cmake"), ("remove", "cmake"), needs_root=True, asks=True),
)


@dataclass(frozen=True, slots=True)
class Tool:
    """A program to time, and how to ask it for a scenario."""

    name: str
    program: str
    arguments: Callable[[Scenario], Argv]
    env: Mapping[str, str] = field(default_factory=dict)

    def argv(self, scenario: Scenario) -> list[str]:
        """Return the command for a scenario."""
        return [self.program, *self.arguments(scenario)]


@dataclass(frozen=True)
class Sample:
    """Every run of one tool on one scenario."""

    scenario: str
    tool: str
    runs: tuple[Usage, ...]

    @cached_property
    def median_ms(self) -> float:
        """The middle time: what a slow run now and then does not change."""
        return statistics.median(usage.seconds for usage in self.runs) * 1e3

    @cached_property
    def best_ms(self) -> float:
        """The fastest time: the least disturbed by the rest of the machine."""
        return min(self.runs).seconds * 1e3

    @cached_property
    def peak_mib(self) -> float:
        """The most memory any run used."""
        return max(usage.max_rss_kib for usage in self.runs) / 1024


def collect(tools: Sequence[Tool], scenarios: Iterable[Scenario], count: int) -> Iterator[Sample]:
    """Run every tool on every scenario, taking turns."""
    for scenario in scenarios:
        commands = {tool.name: (tool.argv(scenario), tool.env) for tool in tools}
        timed = measure_question if scenario.asks else measure
        for argv, env in commands.values():
            timed(argv, env)  # warms the caches, and stops here if it fails
        runs: dict[str, list[Usage]] = {name: [] for name in commands}
        for _ in range(count):
            for name, (argv, env) in commands.items():
                runs[name].append(timed(argv, env))
        for name, usages in runs.items():
            yield Sample(scenario.name, name, tuple(usages))


type Results = Mapping[str, Mapping[str, Sample]]


def by_scenario(samples: Iterable[Sample]) -> Results:
    """Index samples by scenario, then by tool."""
    results: dict[str, dict[str, Sample]] = {}
    for sample in samples:
        results.setdefault(sample.scenario, {})[sample.tool] = sample
    return results


def speedup(tools: Mapping[str, Sample]) -> float:
    """Return how many times faster than dnf5 btd is."""
    return tools["dnf5"].median_ms / tools["btd"].median_ms


def machine() -> str:
    """Describe where the numbers come from."""
    lines = Path("/proc/cpuinfo").read_text(encoding="utf-8").splitlines()
    models = (line.partition(":")[2].strip() for line in lines if line.startswith("model name"))
    cpu = next(models, platform.machine())
    version = run(["rpm", "-q", "--qf", "%{VERSION}", "dnf5"]).stdout
    return f"{platform.freedesktop_os_release()['PRETTY_NAME']}, dnf5 {version}, {cpu}"


def rows(results: Results) -> Iterator[tuple[str, ...]]:
    """Yield the results as table rows, the header first."""
    names = [name for name in next(iter(results.values())) if name != "dnf5"]
    yield ("Command", "dnf5", *names, "btd vs dnf5", "Memory, dnf5", "Memory, btd")
    for scenario, tools in results.items():
        times = (f"{tools[name].median_ms:.0f} ms" for name in names)
        yield (
            scenario,
            f"{tools['dnf5'].median_ms:.0f} ms",
            *times,
            f"{speedup(tools):.1f}x faster",
            f"{tools['dnf5'].peak_mib:.0f} MiB",
            f"{tools['btd'].peak_mib:.0f} MiB",
        )


def as_table(results: Results) -> str:
    """Align the rows in columns."""
    lines = list(rows(results))
    widths = [max(map(len, column)) for column in zip(*lines, strict=True)]
    return "\n".join(
        "  ".join(
            cell.rjust(width) if index else cell.ljust(width)
            for index, (cell, width) in enumerate(zip(line, widths, strict=True))
        )
        for line in lines
    )


def as_markdown(results: Results) -> str:
    """Format the rows as a Markdown table."""
    header, *body = rows(results)
    ruler = ("---", *("---:" for _ in header[1:]))
    return "\n".join(f"| {' | '.join(line)} |" for line in (header, ruler, *body))


def load(path: Path) -> tuple[str, Results]:
    """Read back what ``--format json`` printed: the machine, and its results."""
    saved = json.loads(path.read_text(encoding="utf-8"))
    samples = (
        Sample(entry["scenario"], entry["tool"], tuple(Usage(**usage) for usage in entry["runs"]))
        for entry in saved["samples"]
    )
    return saved["machine"], by_scenario(samples)


def as_json(results: Results, source: str) -> str:
    """Dump every single run."""
    samples = [asdict(sample) for tools in results.values() for sample in tools.values()]
    return json.dumps({"machine": source, "samples": samples}, indent=2)


def as_svg(results: Results, source: str) -> str:
    """Draw the bar chart of the README."""
    transactions = {scenario.name for scenario in SCENARIOS if scenario.needs_root}
    groups = [
        Group(
            scenario,
            tuple(
                Bar(name, sample.median_ms)
                for name, sample in sorted(tools.items(), key=lambda item: item[0] == "dnf5")
            ),
            "Transactions" if scenario in transactions else "Queries",
        )
        for scenario, tools in results.items()
    ]
    return render("btd vs dnf5", f"Median time per command, lower is better · {source}", groups)


def report(results: Results, form: Format, source: str) -> str:
    """Format the results, measured on the machine ``source`` describes."""
    match form:
        case Format.TABLE:
            return as_table(results)
        case Format.MARKDOWN:
            return as_markdown(results)
        case Format.JSON:
            return as_json(results, source)
        case Format.SVG:
            return as_svg(results, source)
        case _:
            assert_never(form)


class Arguments(argparse.Namespace):
    """The command line, typed."""

    runs: int
    format: Format
    also: list[tuple[str, str]]
    only: list[str] | None
    load: Path | None


def named_program(text: str) -> tuple[str, str]:
    """Parse NAME=PATH."""
    name, separator, path = text.partition("=")
    if not (separator and shutil.which(path)):
        message = f"expected NAME=PATH of a program, got {text!r}"
        raise argparse.ArgumentTypeError(message)
    return name, path


def parse_arguments(argv: Sequence[str] | None = None) -> Arguments:
    """Parse the command line."""
    parser = argparse.ArgumentParser(
        prog="btd-bench", description="Time btd against dnf5 doing the same job."
    )
    parser.add_argument(
        "--runs", type=int, default=5, help="timed runs of each command (default: %(default)s)"
    )
    parser.add_argument("--format", type=Format, choices=Format, default=Format.TABLE)
    parser.add_argument("--also", type=named_program, action="append", default=[], metavar="NAME=PATH")
    parser.add_argument("--only", action="append", metavar="TEXT", help="only scenarios whose name has TEXT")
    parser.add_argument(
        "--load", type=Path, metavar="FILE", help="report runs saved as json, running nothing"
    )
    return parser.parse_args(argv, namespace=Arguments())


def main() -> int:
    """Run the benchmark."""
    arguments = parse_arguments()
    if arguments.load:
        source, results = load(arguments.load)
        print(report(results, arguments.format, source))
        return 0
    if shutil.which("dnf5") is None:
        print("btd-bench: dnf5 not found, btd runs on Fedora only", file=sys.stderr)
        return 1
    tools = [
        Tool("dnf5", "dnf5", lambda scenario: scenario.dnf5),
        # With the modules just built too, not those installed.
        Tool("btd", str(built("btd")), lambda scenario: scenario.btd, {"BTD_LIBDIR": str(build_dir())}),
        *(Tool(name, path, lambda scenario: scenario.btd) for name, path in arguments.also),
    ]
    scenarios = [
        scenario
        for scenario in SCENARIOS
        if (os.geteuid() == 0 or not scenario.needs_root)
        and (arguments.only is None or any(text.lower() in scenario.name.lower() for text in arguments.only))
    ]
    if not scenarios:
        print("btd-bench: nothing to run", file=sys.stderr)
        return 1
    results = by_scenario(collect(tools, scenarios, arguments.runs))
    print(report(results, arguments.format, machine()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
