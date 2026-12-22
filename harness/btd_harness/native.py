"""btd's C functions, called through ctypes with checked signatures.

A binding is a stub whose annotations are the single source of truth: the
type checker reads them, and :func:`bind` turns the same annotations into the
C prototype, so the two cannot drift apart::

    @bind
    def evr_cmp(a: bytes, b: bytes, /) -> int: ...
"""

import ctypes
from annotationlib import get_annotations
from collections.abc import Callable
from functools import cache, wraps
from typing import Annotated, Any, Final, TypeAliasType, cast, get_args, get_origin

from btd_harness.paths import built

# Python types with the C type each one is passed as.
type Size = Annotated[int, ctypes.c_size_t]
type U32 = Annotated[int, ctypes.c_uint32]
type I64 = Annotated[int, ctypes.c_int64]
type U64 = Annotated[int, ctypes.c_uint64]
type Pointer = Annotated[int | None, ctypes.c_void_p]
type OutPointer = Annotated[ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
type OutI64 = Annotated[ctypes.c_int64, ctypes.POINTER(ctypes.c_int64)]
type OutBuffer = Annotated[ctypes.Array[ctypes.c_char], ctypes.c_char_p]
type Error = Annotated[bytes | None, ctypes.c_char_p]

_PLAIN: Final[dict[object, Any]] = {
    int: ctypes.c_int,
    bool: ctypes.c_bool,
    bytes: ctypes.c_char_p,
    None: None,
    type(None): None,
}


class NativeError(Exception):
    """A C function returned an error message."""


@cache
def library() -> ctypes.CDLL:
    """Load btd's modules, built as a shared library for the tests."""
    return ctypes.CDLL(str(built("libbtdtest.so")))


def _ctype(annotation: object) -> Any:  # noqa: ANN401 - ctypes types have no common base
    """Return the C type an annotation stands for."""
    if isinstance(annotation, TypeAliasType):
        annotation = annotation.__value__
    if get_origin(annotation) is Annotated:
        return get_args(annotation)[1]
    return _PLAIN[annotation]


def bind[**P, R](stub: Callable[P, R]) -> Callable[P, R]:
    """Bind the C function a stub is named after, with the stub's signature."""
    prototype = {name: _ctype(annotation) for name, annotation in get_annotations(stub).items()}
    restype = prototype.pop("return")

    @wraps(stub)
    def call(*args: P.args, **kwargs: P.kwargs) -> R:
        function = getattr(library(), stub.__name__)
        function.argtypes = list(prototype.values())
        function.restype = restype
        return cast("R", function(*args, **kwargs))

    return call


def check(error: bytes | None) -> None:
    """Raise the error a C function returned, if any."""
    if error is not None:
        raise NativeError(error.decode(errors="replace"))
