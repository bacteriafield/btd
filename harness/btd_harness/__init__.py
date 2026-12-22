"""Typed tools to test and benchmark btd.

- :mod:`btd_harness.native` calls btd's C functions through ctypes.
- :mod:`btd_harness.process` runs programs and captures what they print.
- :mod:`btd_harness.bench` times btd against dnf5 (``uv run btd-bench``).
"""
