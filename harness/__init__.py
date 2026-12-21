"""Typed tools the tests and the benchmark share.

- :mod:`harness.native` calls btd's C functions through ctypes.
- :mod:`harness.process` runs programs, captures what they print and measures them.
- :mod:`harness.terminal` runs a program in a pseudo-terminal, as a user would.
- :mod:`harness.rpmrepo` builds small rpm repositories for transaction tests.
- :mod:`harness.paths` finds btd's build directory.
"""
