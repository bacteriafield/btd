"""The bar chart of the README, as an SVG that follows the reader's color scheme."""

from collections.abc import Iterator, Sequence
from html import escape
from itertools import count
from string.templatelib import Interpolation, Template
from typing import Final, NamedTuple


class Bar(NamedTuple):
    """One tool's time in a group."""

    tool: str
    ms: float


class Group(NamedTuple):
    """A command, with a bar per tool; the first one is btd, the last dnf5."""

    name: str
    bars: tuple[Bar, ...]


WIDTH: Final = 760
LEFT: Final = 210  # where the bars start
RIGHT: Final = 170  # room for the values after them
TOP: Final = 104
BAR: Final = 18
STEP: Final = 20  # from a bar to the next
GAP: Final = 26  # between groups

STYLE: Final = """
text { font-family: system-ui, -apple-system, "Segoe UI", sans-serif; }
.bg { fill: #fcfcfb; } .title { fill: #0b0b0b; font-size: 16px; font-weight: 600; }
.sub, .value { fill: #52514e; font-size: 12px; } .label, .strong { fill: #0b0b0b; font-weight: 600; }
.label { font-size: 13px; }
.tick { fill: #898781; font-size: 11px; font-variant-numeric: tabular-nums; }
.grid { stroke: #e1e0d9; stroke-width: 1; } .axis { stroke: #c3c2b7; stroke-width: 1; }
.s0 { fill: #2a78d6; } .s1 { fill: #1baf7a; } .s2 { fill: #eb6834; }
@media (prefers-color-scheme: dark) {
  .bg { fill: #1a1a19; } .title, .label, .strong { fill: #f0efec; } .sub, .value { fill: #c3c2b7; }
  .grid { stroke: #2c2c2a; } .axis { stroke: #383835; }
  .s0 { fill: #3987e5; } .s1 { fill: #199e70; } .s2 { fill: #d95926; }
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


def ticks(highest: float) -> Iterator[int]:
    """Yield round values from 0 to just below the highest one."""
    step = next(step for step in (10, 20, 50, 100, 200, 250, 500, 1000, 2000, 5000) if highest / step <= 5)  # noqa: PLR2004
    for tick in count(0, step):
        if tick > highest:
            return
        yield tick


def render(title: str, subtitle: str, groups: Sequence[Group]) -> str:
    """Draw the chart."""
    highest = max(bar.ms for group in groups for bar in group.bars)
    scale = (WIDTH - LEFT - RIGHT) / highest
    bars = len(groups[0].bars)
    bottom = TOP + len(groups) * (bars * STEP + GAP)
    height = bottom + 30
    summary = "; ".join(
        f"{group.name}: " + ", ".join(f"{bar.tool} {bar.ms:.0f} ms" for bar in group.bars) for group in groups
    )

    lines = [
        svg(
            t'<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" height="{height}"'
            t' viewBox="0 0 {WIDTH} {height}" role="img" aria-labelledby="t d">'
        ),
        svg(t'<title id="t">{title}</title>'),
        svg(t'<desc id="d">{summary}</desc>'),
        f"<style>{STYLE}</style>",
        svg(t'<rect class="bg" width="{WIDTH}" height="{height}" rx="8"/>'),
        svg(t'<text class="title" x="24" y="34">{title}</text>'),
        svg(t'<text class="sub" x="24" y="54">{subtitle}</text>'),
    ]
    x = 24
    for index, bar in enumerate(groups[0].bars):
        kind = color(index, bars - 1)
        lines.append(svg(t'<rect class="s{kind}" x="{x}" y="72" width="12" height="12" rx="3"/>'))
        lines.append(svg(t'<text class="sub" x="{x + 18}" y="82">{bar.tool}</text>'))
        x += 36 + 7 * len(bar.tool)
    for tick in ticks(highest):
        at = LEFT + tick * scale
        style = "axis" if tick == 0 else "grid"
        label = f"{tick:,} ms" if tick else "0"
        lines.append(svg(t'<line class="{style}" x1="{at}" y1="{TOP}" x2="{at}" y2="{bottom}"/>'))
        lines.append(
            svg(t'<text class="tick" x="{at}" y="{bottom + 16}" text-anchor="middle">{label}</text>')
        )
    for row, group in enumerate(groups):
        y = TOP + row * (bars * STEP + GAP) + GAP // 2
        lines.append(svg(t'<text class="label" x="24" y="{y + bars * STEP / 2 + 4}">{group.name}</text>'))
        slowest = group.bars[-1].ms
        for index, bar in enumerate(group.bars):
            top, length = y + index * STEP, max(bar.ms * scale, 6.0)
            path = (
                f"M{LEFT},{top} h{length - 4:.1f} a4,4 0 0 1 4,4 v{BAR - 8}"
                f" a4,4 0 0 1 -4,4 h-{length - 4:.1f} z"  # only the far corners are round
            )
            lines.append(svg(t'<path class="s{color(index, bars - 1)}" d="{path}"/>'))
            note = f" · {slowest / bar.ms:.1f}x faster" if index == 0 else ""
            weight = "strong" if index == 0 else "plain"
            lines += (
                svg(t'<text class="value" x="{LEFT + length + 6}" y="{top + 13}">'),
                svg(t'<tspan class="{weight}">{bar.ms:.0f} ms</tspan>{note}</text>'),
            )
    return "\n".join([*lines, "</svg>"])
