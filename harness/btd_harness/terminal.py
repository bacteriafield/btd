"""Running a program in a terminal of a given width, to see its colors and wrapping."""

import fcntl
import os
import pty
import struct
import termios
from contextlib import closing
from io import FileIO

from btd_harness.process import Argv, environment


def run_in_terminal(argv: Argv, columns: int, rows: int = 50) -> str:
    """Return everything a program writes to a terminal, with plain newlines."""
    pid, terminal = pty.fork()
    if pid == 0:  # the child, whose standard streams are the terminal
        fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))
        os.execvpe(argv[0], list(argv), environment({"TERM": "xterm"}))
    output = bytearray()
    with closing(FileIO(terminal)) as stream:
        try:
            while chunk := stream.read(65536):
                output += chunk
        except OSError:  # how Linux reports that the program closed it
            pass
    os.waitpid(pid, 0)
    return output.decode().replace("\r\n", "\n")
