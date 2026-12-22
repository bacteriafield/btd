"""Typed tools the tests and the benchmark share.

- :mod:`testkit.native` calls btd's C functions through ctypes.
- :mod:`testkit.process` runs programs, captures what they print and measures them.
- :mod:`testkit.terminal` runs a program in a pseudo-terminal, as a user would.
- :mod:`testkit.rpmrepo` builds small rpm repositories for transaction tests.
- :mod:`testkit.paths` finds btd's build directory.
"""
