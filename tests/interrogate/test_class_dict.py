import gc
import sys
import pytest
from panda3d import core
from direct.extensions_native.extension_native_helpers import Dtool_ObjectToDict, Dtool_funcToMethod

if sys.version_info >= (3, 4):
    from importlib import reload
elif sys.version_info >= (3, 0):
    from imp import reload


@pytest.fixture
def name():
    """Yields an attribute name, which is removed from NodePath afterwards."""
    name = "_test_class_dict_attr"
    assert not hasattr(core.NodePath, name)
    yield name
    if name in core.NodePath.DtoolClassDict:
        # Overwrite it first, so that the type cache is invalidated.
        Dtool_ObjectToDict(core.NodePath, name, None)
        del core.NodePath.DtoolClassDict[name]


def test_class_dict_add_after_failed_lookup(name):
    class Child(core.NodePath):
        pass

    assert not hasattr(core.NodePath, name)
    assert not hasattr(Child, name)

    Dtool_ObjectToDict(core.NodePath, name, 1)
    assert getattr(core.NodePath, name) == 1
    assert getattr(Child, name) == 1


def test_class_dict_replace(name):
    def get():
        return getattr(core.NodePath, name)

    # Do it often enough for the interpreter to specialize the lookup.
    Dtool_ObjectToDict(core.NodePath, name, ["old"] * 3)
    for i in range(100):
        assert get() == ["old"] * 3

    # This destroys the old value.
    Dtool_ObjectToDict(core.NodePath, name, ["new"] * 3)
    assert get() == ["new"] * 3


def test_class_dict_replace_method(name):
    np = core.NodePath("test")

    Dtool_funcToMethod(lambda self: "old", core.NodePath, name)
    for i in range(100):
        assert getattr(np, name)() == "old"

    Dtool_funcToMethod(lambda self: "new", core.NodePath, name)
    gc.collect()
    assert getattr(np, name)() == "new"


def test_class_dict_python_subclass(name):
    # Assigning to a Python subclass has always affected the C++ class.
    class Child(core.NodePath):
        pass

    Dtool_ObjectToDict(Child, name, 1)
    assert name not in Child.__dict__
    assert core.NodePath.__dict__[name] == 1
    assert getattr(core.NodePath, name) == 1


def test_class_dict_invalid():
    with pytest.raises(TypeError):
        Dtool_ObjectToDict(object, "name", 1)
    with pytest.raises(TypeError):
        Dtool_ObjectToDict(core.NodePath("test"), "name", 1)
    with pytest.raises(TypeError):
        Dtool_ObjectToDict(core.NodePath, 123, 1)


def test_class_dict_reload_interval_extensions():
    direct = pytest.importorskip("panda3d.direct")
    from direct.extensions_native import CInterval_extensions

    for i in range(2):
        ival = direct.WaitInterval(1.0)
        ival.setT(0.5)
        assert ival.getT() == 0.5

        func = getattr(direct.CInterval.setT, "__func__", direct.CInterval.setT)
        assert func is direct.CInterval.DtoolClassDict["setT"]

        reload(CInterval_extensions)
