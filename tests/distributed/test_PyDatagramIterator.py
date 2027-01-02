import pytest

pytest.importorskip("panda3d.direct")

from panda3d.core import Datagram
from direct.distributed.PyDatagramIterator import PyDatagramIterator


def make_datagram():
    dg = Datagram()
    dg.add_uint8(1)
    dg.add_uint16(2)
    dg.add_uint32(3)
    return dg


def test_pydgi_constructor_empty():
    dgi = PyDatagramIterator()
    assert dgi.get_current_index() == 0


def test_pydgi_constructor():
    dgi = PyDatagramIterator(make_datagram())
    assert dgi.get_current_index() == 0
    assert dgi.get_uint8() == 1
    assert dgi.get_uint16() == 2
    assert dgi.get_uint32() == 3
    assert dgi.get_remaining_size() == 0


def test_pydgi_constructor_offset():
    dgi = PyDatagramIterator(make_datagram(), 1)
    assert dgi.get_current_index() == 1
    assert dgi.get_uint16() == 2
    assert dgi.get_uint32() == 3
    assert dgi.get_remaining_size() == 0

