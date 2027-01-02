from panda3d import core
from panda3d.core import Filename, Multifile, StringStream, IStreamWrapper

import struct
import zlib

import pytest


# Larger than any of the stream buffers.
SUBFILE_DATA = [bytes([65 + i]) * 20000 for i in range(3)]


@pytest.fixture(params=[1, 64], ids=['unscaled', 'scaled'])
def appended_multifile(request, tmp_path):
    """Contents of a multifile with an index that is split into three parts,
    with the data of the previously added subfiles in between."""

    path = tmp_path / 'appended.mf'
    m = Multifile()
    assert m.open_write(Filename.from_os_specific(str(path)))
    m.set_scale_factor(request.param)
    for i, data in enumerate(SUBFILE_DATA):
        stream = StringStream(data)
        assert m.add_subfile('file%d' % i, stream, 0)
        assert m.flush()
    assert m.get_scale_factor() == request.param
    m.close()
    return path.read_bytes()


def test_multifile_read_empty():
    stream = StringStream(b'pmf\x00\n\r\x01\x00\x01\x00\x01\x00\x00\x00\xdb\x9d7\\\x00\x00\x00\x00')
    wrapper = IStreamWrapper(stream)

    m = Multifile()
    assert m.open_read(wrapper)
    assert m.is_read_valid()
    assert m.get_num_subfiles() == 0
    m.close()


def test_multifile_password():
    m = Multifile()

    m.set_encryption_password('Panda3D rocks!')
    assert m.get_encryption_password() == 'Panda3D rocks!'

    m.set_encryption_password(b'Panda3D is awesome!')
    assert m.get_encryption_password() == 'Panda3D is awesome!'

    m.set_encryption_password(b'\xc4\x97\xa1\x01\x85\xb6')
    assert m.get_encryption_password() == b'\xc4\x97\xa1\x01\x85\xb6'


@pytest.mark.parametrize('offset', [0, 5000])
def test_multifile_read_appended(appended_multifile, offset):
    stream = StringStream(b'\xff' * offset + appended_multifile)
    wrapper = IStreamWrapper(stream)

    m = Multifile()
    assert m.open_read(wrapper, False, offset)
    assert m.needs_repack()
    assert list(m.get_subfile_names()) == ['file0', 'file1', 'file2']
    for i, data in enumerate(SUBFILE_DATA):
        assert m.read_subfile(i) == data
    m.close()


@pytest.mark.skipif(not hasattr(core, 'IDecompressStream'), reason="requires zlib")
def test_multifile_read_index_unseekable(appended_multifile):
    # A decompress stream can't seek forward, but we can still read the index.
    source = StringStream(zlib.compress(appended_multifile))
    stream = core.IDecompressStream(source, False)
    wrapper = IStreamWrapper(stream)

    m = Multifile()
    assert m.open_read(wrapper)
    assert m.needs_repack()
    assert list(m.get_subfile_names()) == ['file0', 'file1', 'file2']
    m.close()


def test_multifile_read_truncated(appended_multifile):
    # Cut it off before the second part of the index.
    stream = StringStream(appended_multifile[:10000])
    wrapper = IStreamWrapper(stream)

    m = Multifile()
    assert not m.open_read(wrapper)
    assert not m.is_read_valid()


@pytest.mark.skipif(not hasattr(core, 'IDecompressStream'), reason="requires zlib")
def test_multifile_read_truncated_unseekable(appended_multifile):
    source = StringStream(zlib.compress(appended_multifile[:10000]))
    stream = core.IDecompressStream(source, False)
    wrapper = IStreamWrapper(stream)

    m = Multifile()
    assert not m.open_read(wrapper)
    assert not m.is_read_valid()


def test_multifile_read_index_loop(appended_multifile):
    # Make the first index entry point back to itself.
    data = bytearray(appended_multifile)
    scale_factor, = struct.unpack_from('<I', data, 10)
    word = (18 + scale_factor - 1) // scale_factor
    struct.pack_into('<I', data, word * scale_factor, word)

    stream = StringStream(bytes(data))
    wrapper = IStreamWrapper(stream)

    m = Multifile()
    assert not m.open_read(wrapper)
    assert not m.is_read_valid()
