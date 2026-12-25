__all__ = ["Dtool_ObjectToDict", "Dtool_funcToMethod"]

import sys
from panda3d.core import Dtool_AddToDictionary

def Dtool_ObjectToDict(cls, name, obj):
    """Adds obj to the given class under the given name.  Use this instead of
    writing to cls.DtoolClassDict directly, which does not invalidate Python's
    type cache, so that the change may not be seen."""
    Dtool_AddToDictionary(cls, name, obj)

def Dtool_funcToMethod(func, cls, method_name=None):
    """Adds func to class so it is an accessible method; use method_name to specify the name to be used for calling the method.
    The new method is accessible to any instance immediately."""
    if sys.version_info < (3, 0):
        func.im_class = cls
        func.im_func = func
        func.im_self = None
    func.__func__ = func
    func.__self__ = None
    if not method_name:
        method_name = func.__name__
    Dtool_AddToDictionary(cls, method_name, func)
