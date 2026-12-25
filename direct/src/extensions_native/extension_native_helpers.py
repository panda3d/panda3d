from __future__ import annotations

__all__ = ["Dtool_ObjectToDict", "Dtool_funcToMethod"]

from collections.abc import Callable
from panda3d.core import Dtool_AddToDictionary

def Dtool_ObjectToDict(cls, name, obj):
    """Adds obj to the given class under the given name.  Use this instead of
    writing to cls.DtoolClassDict directly, which does not invalidate Python's
    type cache, so that the change may not be seen."""
    Dtool_AddToDictionary(cls, name, obj)


def Dtool_funcToMethod(func: Callable, cls, method_name: str | None = None) -> None:
    """Adds func to class so it is an accessible method; use method_name to specify the name to be used for calling the method.
    The new method is accessible to any instance immediately."""
    func.__func__ = func  # type: ignore[attr-defined]
    func.__self__ = None  # type: ignore[attr-defined]
    if not method_name:
        method_name = func.__name__
    Dtool_AddToDictionary(cls, method_name, func)
