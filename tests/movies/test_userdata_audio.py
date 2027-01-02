from panda3d.core import UserDataAudio


def test_userdata_audio_sample():
    uda = UserDataAudio(48000, 2, False)
    assert uda.sample_rate == 48000
    assert uda.num_channels == 2
    assert uda.num_samples == 0

    # Need to add all data up-front
    uda.append(b'AaBbCcDdEeFf')
    uda.done()

    cursor = uda.open()
    assert cursor.ready() == 3

    assert cursor.read_samples(1) == b'AaBb'
    assert uda.num_samples == 3
    assert cursor.ready() == 2

    # Read more than we have
    assert cursor.read_samples(100) == b'CcDdEeFf'
    assert uda.num_samples == 3
    assert cursor.ready() == 0

    # Okay to open another cursor
    cursor2 = uda.open()
    assert cursor.ready() == 0
    assert cursor2.ready() == 3
    assert cursor2.read_samples(3) == b'AaBbCcDdEeFf'
    assert cursor2.ready() == 0


def test_userdata_audio_remove_after_read():
    uda = UserDataAudio(48000, 2, True)
    assert uda.sample_rate == 48000
    assert uda.num_channels == 2
    assert uda.num_samples == 0

    cursor = uda.open()
    assert cursor.ready() == 0
    assert cursor.read_samples(2) == b''

    # One word is two bytes, times two channels
    uda.append(b'AaBbCcDdEeFf')
    assert uda.num_samples == 3
    assert cursor.ready() == 3

    # Read one sample and check, it should remove it
    assert cursor.read_samples(1) == b'AaBb'
    assert uda.num_samples == 2
    assert cursor.ready() == 2

    # Reading more than we have is safe
    assert cursor.read_samples(100) == b'CcDdEeFf'
    assert uda.num_samples == 0
    assert cursor.ready() == 0

    # Opening another cursor is okay after deleting the first one
    del cursor
    cursor = uda.open()
    assert cursor is not None
    assert cursor.ready() == 0

def test_userdata_audio_seek():
    uda = UserDataAudio(48000, 2, False)
    uda.append(b'AaBbCcDdEeFf')
    uda.done()

    cursor = uda.open()
    assert cursor.can_seek()
    assert cursor.length() == 3 / 48000
    assert cursor.tell() == 0

    # Seek forward to the second sample
    cursor.seek(1 / 48000)
    assert cursor.tell() == 1 / 48000
    assert cursor.ready() == 2
    assert cursor.read_samples(1) == b'CcDd'
    assert cursor.tell() == 2 / 48000
    assert cursor.ready() == 1

    # Seeking is absolute, not relative to the current position
    cursor.seek(1 / 48000)
    assert cursor.tell() == 1 / 48000
    assert cursor.read_samples(100) == b'CcDdEeFf'

    # Seeking does not affect other cursors
    cursor2 = uda.open()
    assert cursor2.read_samples(1) == b'AaBb'
    cursor.seek(2 / 48000)
    assert cursor2.ready() == 2
    assert cursor2.read_samples(1) == b'CcDd'
    assert cursor.read_samples(1) == b'EeFf'

    # Rewind to the beginning
    cursor.seek(0)
    assert cursor.tell() == 0
    assert cursor.ready() == 3
    assert cursor.read_samples(3) == b'AaBbCcDdEeFf'

    # Seek exactly to the end
    cursor.seek(cursor.length())
    assert cursor.tell() == cursor.length()
    assert cursor.ready() == 0
    assert cursor.read_samples(1) == b''

    # Out-of-range positions are clamped
    cursor.seek(100)
    assert cursor.tell() == cursor.length()
    assert cursor.ready() == 0
    assert cursor.read_samples(1) == b''

    cursor.seek(-1)
    assert cursor.tell() == 0
    assert cursor.ready() == 3
    assert cursor.read_samples(1) == b'AaBb'


def test_userdata_audio_remove_after_read_seek():
    uda = UserDataAudio(48000, 2, True)
    uda.append(b'AaBbCcDdEeFf')

    cursor = uda.open()
    assert not cursor.can_seek()
    assert cursor.read_samples(1) == b'AaBb'

    # Seeking can't bring back removed samples, nor does it skip any
    cursor.seek(0)
    assert uda.num_samples == 2
    assert cursor.ready() == 2
    assert cursor.read_samples(2) == b'CcDdEeFf'
