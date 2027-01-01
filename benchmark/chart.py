"""The bar chart of the README, as an SVG that follows the reader's color scheme."""

from collections.abc import Iterator, Sequence
from html import escape
from itertools import groupby
from string.templatelib import Interpolation, Template
from typing import Final, NamedTuple


class Bar(NamedTuple):
    """One tool's time in a group."""

    tool: str
    ms: float


class Group(NamedTuple):
    """A command, with a bar per tool; the first one is btd, the last dnf5."""

    name: str  # "command, when": what follows the comma goes on a line below
    bars: tuple[Bar, ...]
    section: str = ""


WIDTH: Final = 840
MARGIN: Final = 36
LEFT: Final = 212  # where the bars start
LONGEST: Final = 410  # the slowest command's bar
TOP: Final = 92  # where the first section starts
HEADING: Final = 40  # a section's name
BAR: Final = 14
STEP: Final = 17  # from a bar to the next
GAP: Final = 22  # between groups
ROUND: Final = 4  # the radius of a bar's far corners

# btd stands out, and dnf5 is what it is compared with: a gray.
STYLE: Final = """
text { font-family: system-ui, -apple-system, "Segoe UI", sans-serif; font-size: 12px; fill: #52514e; }
.card { fill: #fcfcfb; stroke: #e1e0d9; } .line { stroke: #e1e0d9; }
.title { font-size: 21px; font-weight: 700; letter-spacing: -.3px; }
.title, .label, .strong, .times { fill: #0b0b0b; }
.label { font-size: 14px; font-weight: 600; } .strong { font-weight: 700; }
.times { font-size: 22px; font-weight: 700; letter-spacing: -.5px; }
.section { font-size: 11px; font-weight: 600; letter-spacing: 1.2px; }
.s0 { fill: #2a78d6; } .s1 { fill: #1baf7a; } .s2 { fill: #c3c2b7; }
@media (prefers-color-scheme: dark) {
  text { fill: #c3c2b7; } .card { fill: #1a1a19; stroke: #383835; } .line { stroke: #383835; }
  .title, .label, .strong, .times { fill: #f0efec; }
  .s0 { fill: #3987e5; } .s1 { fill: #199e70; } .s2 { fill: #5f5e59; }
}
"""


def svg(template: Template) -> str:
    """Render a template, escaping every interpolated text."""
    parts: list[str] = []
    for part in template:
        match part:
            case str():
                parts.append(part)
            case Interpolation(value=float() as value, format_spec=""):
                parts.append(f"{value:.1f}")
            case Interpolation(value=value, format_spec=spec):
                parts.append(escape(format(value, spec)))
    return "".join(parts)


def color(index: int, last: int) -> int:
    """Pick a bar's color: btd is always the first one, dnf5 the last."""
    return 2 if index == last else index


def legend(tools: Sequence[str]) -> Iterator[str]:
    """Name the colors, in the top right corner."""
    x = WIDTH - MARGIN
    for index, tool in reversed(list(enumerate(tools))):
        x -= 7 * len(tool)
        yield svg(t'<text x="{x}" y="43">{tool}</text>')
        x -= 18
        yield svg(
            t'<rect class="s{color(index, len(tools) - 1)}" x="{x}" y="33" width="12" height="12" rx="4"/>'
        )
        x -= 18


def row(group: Group, y: int, scale: float) -> Iterator[str]:
    """Draw a command: its name, a bar per tool and how much faster btd is."""
    middle = y + (len(group.bars) * STEP - STEP + BAR) / 2
    name, _, when = group.name.partition(", ")
    yield svg(t'<text class="label" x="{MARGIN}" y="{middle + (-2 if when else 5)}">{name}</text>')
    if when:
        yield svg(t'<text x="{MARGIN}" y="{middle + 14}">{when}</text>')
    for index, bar in enumerate(group.bars):
        top, length = y + index * STEP, max(bar.ms * scale, 2.0 * ROUND)
        path = (
            f"M{LEFT},{top} h{length - ROUND:.1f} a{ROUND},{ROUND} 0 0 1 {ROUND},{ROUND} v{BAR - 2 * ROUND}"
            f" a{ROUND},{ROUND} 0 0 1 -{ROUND},{ROUND} h-{length - ROUND:.1f} z"
        )
        yield svg(t'<path class="s{color(index, len(group.bars) - 1)}" d="{path}"/>')
        weight = "strong" if index == 0 else "plain"
        yield svg(t'<text class="{weight}" x="{LEFT + length + 8}" y="{top + 11}">{bar.ms:.0f} ms</text>')
    times = group.bars[-1].ms / group.bars[0].ms
    yield svg(
        t'<text class="times" x="{WIDTH - MARGIN}" y="{middle + 8}" text-anchor="end">{times:.1f}×</text>'  # noqa: RUF001
    )


def render(title: str, subtitle: str, groups: Sequence[Group]) -> str:
    """Draw the chart."""
    scale = LONGEST / max(bar.ms for group in groups for bar in group.bars)
    summary = "; ".join(
        f"{group.name}: " + ", ".join(f"{bar.tool} {bar.ms:.0f} ms" for bar in group.bars) for group in groups
    )
    body: list[str] = []
    y = TOP
    for index, (section, members) in enumerate(groupby(groups, key=lambda group: group.section)):
        body.append(svg(t'<line class="line" x1="{MARGIN}" y1="{y}" x2="{WIDTH - MARGIN}" y2="{y}"/>'))
        body.append(svg(t'<text class="section" x="{MARGIN}" y="{y + 25}">{section.upper()}</text>'))
        if index == 0:
            x = WIDTH - MARGIN
            body.append(svg(t'<text x="{x}" y="{y + 25}" text-anchor="end">times faster</text>'))
        y += HEADING
        for group in members:
            body += row(group, y, scale)
            y += len(group.bars) * STEP + GAP
    height = y + 8
    return "\n".join(
        [
            svg(
                t'<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" height="{height}"'
                t' viewBox="0 0 {WIDTH} {height}" role="img" aria-labelledby="t d">'
            ),
            svg(t'<title id="t">{title}</title>'),
            svg(t'<desc id="d">{summary}</desc>'),
            f"<style>{STYLE}</style>",
            svg(t'<rect class="card" x=".5" y=".5" width="{WIDTH - 1}" height="{height - 1}" rx="16"/>'),
            svg(t'<text class="title" x="{MARGIN}" y="46">{title}</text>'),
            svg(t'<text x="{MARGIN}" y="68">{subtitle}</text>'),
            *legend([bar.tool for bar in groups[0].bars]),
            *body,
            "</svg>",
        ]
    )
