"""The benchmark's statistics and reports, on made-up runs."""

import json
import xml.etree.ElementTree as ET
from collections.abc import Sequence

import pytest

from btd_harness import bench
from btd_harness.bench import Format, Results, Sample, by_scenario, parse_arguments, report
from btd_harness.process import Usage, measure


def sample(scenario: str, tool: str, milliseconds: Sequence[int]) -> Sample:
    return Sample(scenario, tool, tuple(Usage(ms / 1000, 2048 * ms) for ms in milliseconds))


@pytest.fixture
def results(monkeypatch: pytest.MonkeyPatch) -> Results:
    monkeypatch.setattr(bench, "machine", lambda: "a <fast> machine")
    return by_scenario(
        [
            sample("Search", "dnf5", (700, 720, 900)),
            sample("Search", "btd", (40, 20, 30)),
            sample("Info", "dnf5", (600, 600, 600)),
            sample("Info", "btd", (60, 60, 60)),
        ]
    )


def test_statistics() -> None:
    one = sample("x", "btd", (40, 20, 30))
    assert one.median_ms == pytest.approx(30)
    assert one.best_ms == pytest.approx(20)
    assert one.peak_mib == pytest.approx(80)


def test_markdown(results: Results) -> None:
    header, ruler, search, info = report(results, Format.MARKDOWN).splitlines()
    assert header.count("|") == ruler.count("|") == search.count("|")
    assert "| 720 ms | 30 ms | 24.0x faster |" in search
    assert "| 600 ms | 60 ms | 10.0x faster |" in info


def test_table_is_aligned(results: Results) -> None:
    lines = report(results, Format.TABLE).splitlines()
    assert len({len(line) for line in lines}) == 1


def test_json_has_every_run(results: Results) -> None:
    samples = json.loads(report(results, Format.JSON))["samples"]
    assert [len(entry["runs"]) for entry in samples] == [3] * 4


def test_svg_is_well_formed_and_escaped(results: Results) -> None:
    drawing = ET.fromstring(report(results, Format.SVG))  # noqa: S314 - made right here
    texts = ["".join(node.itertext()) for node in drawing.iter("{http://www.w3.org/2000/svg}text")]
    assert "Median wall time · a <fast> machine" in texts
    assert "\n30 ms · 24.0x faster" in texts


def test_measure_reports_time_and_memory() -> None:
    usage = measure(["sh", "-c", "sleep 0.05"])
    assert usage.seconds >= 0.05
    assert usage.max_rss_kib > 0


def test_arguments() -> None:
    arguments = parse_arguments(["--runs", "3", "--format", "svg", "--also", "shell=sh"])
    assert (arguments.runs, arguments.format, arguments.also) == (3, Format.SVG, [("shell", "sh")])
    with pytest.raises(SystemExit):
        parse_arguments(["--also", "no-such-program"])
