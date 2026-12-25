from panda3d.core import StringStream

# Beyond the range of a signed 32-bit int
LARGE = 3 << 30


def test_stringstream_seekg_large():
    # Seeking past the end does not allocate anything.
    stream = StringStream(b"abcdef")
    stream.seekg(LARGE)
    assert stream.tellg() == LARGE
    stream.seekg(-10, StringStream.cur)
    assert stream.tellg() == LARGE - 10
    stream.seekg(LARGE, StringStream.end)
    assert stream.tellg() == LARGE + 6


def test_stringstream_seekp_large():
    # As long as we don't write there, this does not allocate anything.
    stream = StringStream(b"abcdef")
    stream.seekp(LARGE)
    assert stream.tellp() == LARGE
    stream.seekp(-10, StringStream.cur)
    assert stream.tellp() == LARGE - 10
    stream.seekp(LARGE, StringStream.end)
    assert stream.tellp() == LARGE + 6
    assert stream.get_data_size() == 6
