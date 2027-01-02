from panda3d.core import Ramfile


def test_ramfile_init():
    # Default constructor
    ramfile = Ramfile()
    assert ramfile.get_data() == b''
    assert ramfile.get_data_size() == 0
    assert ramfile.tell() == 0

    # Empty data
    ramfile = Ramfile(b'')
    assert ramfile.get_data() == b''
    assert ramfile.get_data_size() == 0
    assert ramfile.tell() == 0

    # With initial contents
    ramfile = Ramfile(b'A\nB')
    assert ramfile.get_data() == b'A\nB'
    assert ramfile.get_data_size() == 3
    assert ramfile.tell() == 0


def test_ramfile_get_data():
    # Empty file
    ramfile = Ramfile(b'')
    assert ramfile.get_data() == b''
    assert ramfile.get_data_size() == 0

    # Regardless of the current position
    ramfile = Ramfile(b'A\nB\nC')
    assert ramfile.read(2) == b'A\n'
    assert ramfile.get_data() == b'A\nB\nC'
    assert ramfile.get_data_size() == 5

    # Preserve null byte
    ramfile = Ramfile(b'\x00\x00')
    assert ramfile.get_data() == b'\x00\x00'
    assert ramfile.get_data_size() == 2


def test_ramfile_read():
    # Empty file
    ramfile = Ramfile(b'')
    assert ramfile.read(10) == b''
    assert ramfile.tell() == 0

    # Read zero bytes
    ramfile = Ramfile(b'A')
    assert ramfile.read(0) == b''
    assert ramfile.tell() == 0

    # Read in pieces
    ramfile = Ramfile(b'ABCDEF')
    assert ramfile.read(2) == b'AB'
    assert ramfile.tell() == 2
    assert ramfile.read(3) == b'CDE'
    assert ramfile.tell() == 5

    # EOF before end of requested length
    assert ramfile.read(10) == b'F'
    assert ramfile.tell() == 6
    assert ramfile.read(10) == b''
    assert ramfile.tell() == 6

    # Seek back
    ramfile.seek(1)
    assert ramfile.read(2) == b'BC'

    # Preserve null byte
    ramfile = Ramfile(b'\x00\x00')
    assert ramfile.read(2) == b'\x00\x00'


def test_ramfile_readline():
    # Empty file
    ramfile = Ramfile(b'')
    assert ramfile.readline() == b''
    assert ramfile.readline() == b''

    # Single line without newline
    ramfile = Ramfile(b'A')
    assert ramfile.readline() == b'A'
    assert ramfile.readline() == b''

    # Single newline
    ramfile = Ramfile(b'\n')
    assert ramfile.readline() == b'\n'
    assert ramfile.readline() == b''

    # Line with text followed by empty line
    ramfile = Ramfile(b'A\n\n')
    assert ramfile.readline() == b'A\n'
    assert ramfile.tell() == 2
    assert ramfile.readline() == b'\n'
    assert ramfile.readline() == b''

    # Starting in the middle of a line
    ramfile = Ramfile(b'ABC\nDEF')
    ramfile.seek(1)
    assert ramfile.readline() == b'BC\n'
    assert ramfile.readline() == b'DEF'
    assert ramfile.readline() == b''

    # Preserve null byte
    ramfile = Ramfile(b'\x00\x00')
    assert ramfile.readline() == b'\x00\x00'


def test_ramfile_readlines():
    # Empty file
    ramfile = Ramfile(b'')
    assert ramfile.readlines() == []

    # Single line without newline
    ramfile = Ramfile(b'A')
    assert ramfile.readlines() == [b'A']
    assert ramfile.readlines() == []

    # Single newline
    ramfile = Ramfile(b'\n')
    assert ramfile.readlines() == [b'\n']
    assert ramfile.readlines() == []

    # Line with text followed by empty line
    ramfile = Ramfile(b'A\n\n')
    assert ramfile.readlines() == [b'A\n', b'\n']
    assert ramfile.readlines() == []

    # Multiple lines
    ramfile = Ramfile(b'A\nB\nC')
    assert ramfile.readlines() == [b'A\n', b'B\n', b'C']
    assert ramfile.readlines() == []

    # Only the remaining lines
    ramfile.seek(0)
    assert ramfile.readline() == b'A\n'
    assert ramfile.readlines() == [b'B\n', b'C']

    # Preserve null byte
    ramfile = Ramfile(b'\x00\x00')
    assert ramfile.readlines() == [b'\x00\x00']


def test_ramfile_seek_past_end():
    # Seeking past the end is not an error, there is just nothing to read.
    ramfile = Ramfile(b'A\nB')
    ramfile.seek(100)
    assert ramfile.tell() == 100
    assert ramfile.read(10) == b''
    assert ramfile.readline() == b''
    assert ramfile.readlines() == []
    assert ramfile.tell() == 100
    assert ramfile.get_data() == b'A\nB'

    # Also in an empty file
    ramfile = Ramfile()
    ramfile.seek(1)
    assert ramfile.read(1) == b''
    assert ramfile.readline() == b''
    assert ramfile.readlines() == []

    # Data pointer is left past the end when the contents are cleared
    ramfile = Ramfile(b'ABCDEF')
    assert ramfile.read(4) == b'ABCD'
    ramfile.clear()
    assert ramfile.read(1) == b''
    assert ramfile.readline() == b''
    assert ramfile.readlines() == []
