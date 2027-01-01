"""The benchmark's statistics and reports, on made-up runs."""

import json
import subprocess
import xml.etree.ElementTree as ET
from collections.abc import Sequence
from pathlib import Path

import pytest

from benchmark.bench import Format, Results, Sample, by_scenario, load, parse_arguments, report
from testkit.process import Output, Usage, measure, measure_question

MACHINE = "a <fast> machine"


def sample(scenario: str, tool: str, milliseconds: Sequence[int]) -> Sample:
    return Sample(scenario, tool, tuple(Usage(ms / 1000, 2048 * ms) for ms in milliseconds))


@pytest.fixture
def results() -> Results:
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
    header, ruler, search, info = report(results, Format.MARKDOWN, MACHINE).splitlines()
    assert header.count("|") == ruler.count("|") == search.count("|")
    assert "| 720 ms | 30 ms | 24.0x faster |" in search
    assert "| 600 ms | 60 ms | 10.0x faster |" in info


def test_table_is_aligned(results: Results) -> None:
    lines = report(results, Format.TABLE, MACHINE).splitlines()
    assert len({len(line) for line in lines}) == 1


def test_json_has_every_run(results: Results) -> None:
    samples = json.loads(report(results, Format.JSON, MACHINE))["samples"]
    assert [len(entry["runs"]) for entry in samples] == [3] * 4


def test_saved_runs_give_the_same_report(results: Results, tmp_path: Path) -> None:
    saved = tmp_path / "runs.json"
    saved.write_text(report(results, Format.JSON, MACHINE), encoding="utf-8")
    assert load(saved) == (MACHINE, results)


def test_svg_is_well_formed_and_escaped(results: Results) -> None:
    drawing = ET.fromstring(report(results, Format.SVG, MACHINE))  # noqa: S314 - made right here
    texts = ["".join(node.itertext()) for node in drawing.iter("{http://www.w3.org/2000/svg}text")]
    assert "Median time per command, lower is better · a <fast> machine" in texts
    assert {"Search", "30 ms", "720 ms", "24.0×"} <= set(texts)  # noqa: RUF001


def test_measure_reports_time_and_memory() -> None:
    usage = measure(["sh", "-c", "sleep 0.05"])
    assert usage.seconds >= 0.05
    assert usage.max_rss_kib > 0


def test_without_noise_drops_what_dnf5_downloads_while_loading() -> None:
    stderr = (
        "Updating and loading repositories:\n"
        " Fedora 45 - x86_64  100% |   4.7 MiB/s |  56.5 MiB |  00m12s\n"
        ">>> Status code: 503 for https://mirrors.fedoraproject.org/metalink\n"
        "Repositories loaded.\n"
        " kept: not loading\n"
        "warning: avoid running btd as root\n"
        "No match for argument: x\n"
    )
    out = Output(stdout="", stderr=stderr, code=0).without_noise()
    assert out.stderr == " kept: not loading\nNo match for argument: x\n"


def test_arguments() -> None:
    arguments = parse_arguments(["--runs", "3", "--format", "svg", "--also", "shell=sh"])
    assert (arguments.runs, arguments.format, arguments.also) == (3, Format.SVG, [("shell", "sh")])
    with pytest.raises(SystemExit):
        parse_arguments(["--also", "no-such-program"])


def test_measure_question() -> None:
    asks = measure_question(["sh", "-c", "sleep 0.1; printf 'Is this ok [y/N]: '; read answer; sleep 0.5"])
    assert 0.1 <= asks.seconds < 0.5
    with pytest.raises(subprocess.CalledProcessError):
        measure_question(["true"])
