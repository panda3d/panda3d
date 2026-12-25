/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file test_stream_seek.cxx
 * @author rdb
 * @date 2026-12-23
 */

#include "pandabase.h"
#include "filename.h"
#include "pandaFileStream.h"
#include "streamWrapper.h"
#include "stringStream.h"
#include "subStream.h"
#include "encryptStream.h"
#include "zStream.h"

#include "catch_amalgamated.hpp"

#include <random>
#include <sstream>

namespace {
  // Not a multiple of any buffer size, so that the last read is a short one.
  std::string make_data(size_t size = 20011) {
    std::string data(size, '\0');
    for (size_t i = 0; i < size; ++i) {
      data[i] = (char)((i * 31 + i / 251) & 0xff);
    }
    return data;
  }

  // Performs random seeks and reads, checking the result against the data.
  void check_random_access(std::istream &in, const std::string &data) {
    std::mt19937 rng(1234);
    std::streamoff size = data.size();
    std::streamoff pos = 0;
    char buffer[6000];

    for (int i = 0; i < 5000; ++i) {
      // Mix short distances, which stay in the buffer, with long ones.
      std::streamoff range = (rng() % 2) ? 64 : size;
      std::streamoff target = pos + (std::streamoff)(rng() % (2 * range + 1)) - range;
      target = std::max((std::streamoff)0, std::min(size, target));

      switch (rng() % 4) {
      case 0:
        in.seekg(target, std::ios::beg);
        pos = target;
        break;
      case 1:
        in.seekg(target - pos, std::ios::cur);
        pos = target;
        break;
      case 2:
        in.seekg(target - size, std::ios::end);
        pos = target;
        break;
      default:
        break;
      }
      REQUIRE(in.good());
      REQUIRE((std::streamoff)in.tellg() == pos);

      size_t length = rng() % ((rng() % 2) ? 32 : sizeof(buffer));
      size_t expected = std::min(length, (size_t)(size - pos));
      in.read(buffer, length);
      REQUIRE((size_t)in.gcount() == expected);
      REQUIRE(data.compare(pos, expected, buffer, expected) == 0);
      pos += expected;
      in.clear();
      REQUIRE((std::streamoff)in.tellg() == pos);
    }
  }

  // Counts the number of times that a read was requested from the source.
  class CountingBuf : public std::stringbuf {
  public:
    CountingBuf(const std::string &data) : std::stringbuf(data, std::ios::in) {}

    std::streamsize xsgetn(char *into, std::streamsize n) override {
      ++_num_reads;
      return std::stringbuf::xsgetn(into, n);
    }

    int _num_reads = 0;
  };

  // A stream that can be read, but not seeked.
  class UnseekableBuf : public std::stringbuf {
  public:
    UnseekableBuf(const std::string &data) : std::stringbuf(data, std::ios::in) {}

  protected:
    pos_type seekoff(off_type, std::ios_base::seekdir, std::ios_base::openmode) override {
      return pos_type(off_type(-1));
    }
    pos_type seekpos(pos_type, std::ios_base::openmode) override {
      return pos_type(off_type(-1));
    }
  };
}

TEST_CASE("StringStream supports random access", "[express]") {
  std::string data = make_data();
  StringStream in(data);
  check_random_access(in, data);
}

TEST_CASE("ISubStream supports random access", "[express]") {
  std::string data = make_data();
  std::istringstream source("header" + data + "trailer");
  IStreamWrapper wrapper(&source, false);
  ISubStream in(&wrapper, 6, 6 + data.size());
  check_random_access(in, data);
}

TEST_CASE("pifstream supports random access", "[express]") {
  std::string data = make_data();
  Filename filename = Filename::temporary("", "seek");
  filename.set_binary();
  {
    pofstream out;
    REQUIRE(filename.open_write(out, true));
    out.write(data.data(), data.size());
  }
  {
    pifstream in;
    REQUIRE(filename.open_read(in));
    check_random_access(in, data);
  }
  filename.unlink();
}

TEST_CASE("pfstream sees written data after seeking", "[express]") {
  Filename filename = Filename::temporary("", "seek");
  filename.set_binary();
  {
    pfstream stream;
    REQUIRE(filename.open_read_write(stream, true));
    stream.write("abcdefgh", 8);
    stream.seekg(0);
    CHECK(stream.get() == 'a');

    // This position is in the read buffer, but the buffer is now outdated.
    stream.seekp(2);
    stream.write("XY", 2);
    stream.seekg(2);
    CHECK(stream.get() == 'X');
    CHECK(stream.get() == 'Y');
    CHECK(stream.get() == 'e');
  }
  filename.unlink();
}

TEST_CASE("SubStream sees written data after seeking", "[express]") {
  std::stringstream source("abcdefgh");
  StreamWrapper wrapper(&source, false);
  SubStream stream(&wrapper, 0, 8);
  CHECK(stream.get() == 'a');

  stream.seekp(2);
  stream.write("XY", 2);
  stream.seekg(2);
  CHECK(stream.get() == 'X');
  CHECK(stream.get() == 'Y');
  CHECK(stream.get() == 'e');
}

// We can't use SKIP() for this, since it requires exceptions to be enabled.
#if NATIVE_WORDSIZE >= 64
TEST_CASE("StringStream can seek past 2 GiB", "[express]") {
  // Seeking past the end is allowed, so we don't need that much data.
  std::streamoff pos = (std::streamoff)3 << 30;
  StringStream stream("abc");
  stream.seekg(pos);
  CHECK((std::streamoff)stream.tellg() == pos);
  stream.seekg(5, std::ios::cur);
  CHECK((std::streamoff)stream.tellg() == pos + 5);
  stream.seekp(pos);
  CHECK((std::streamoff)stream.tellp() == pos);
}
#endif  // NATIVE_WORDSIZE

TEST_CASE("StringStream refuses to seek before the beginning", "[express]") {
  StringStream stream("abc");
  CHECK(stream.get() == 'a');
  stream.seekg(-5, std::ios::cur);
  CHECK(stream.fail());
  stream.clear();
  CHECK(stream.get() == 'b');
}

TEST_CASE("ISubStream keeps its buffer for tellg and short seeks", "[express]") {
  CountingBuf buf(make_data(1000));
  std::istream source(&buf);
  IStreamWrapper wrapper(&source, false);
  ISubStream in(&wrapper, 0, 1000);
  in.get();
  int num_reads = buf._num_reads;

  for (int i = 0; i < 20; ++i) {
    in.tellg();
    in.seekg(3, std::ios::cur);
    in.get();
    in.seekg((std::streamoff)in.tellg() + 3);
    in.get();
  }
  CHECK(in.good());
  CHECK(buf._num_reads == num_reads);
}

TEST_CASE("IStreamWrapper::seek_read fails on an unseekable stream", "[express]") {
  UnseekableBuf buf("abcdefgh");
  std::istream source(&buf);
  IStreamWrapper wrapper(&source, false);

  char buffer[4];
  std::streamsize read_bytes = -1;
  bool eof = false;
  wrapper.seek_read(2, buffer, 4, read_bytes, eof);
  CHECK(read_bytes == 0);
  CHECK(eof);
}

#ifdef HAVE_ZLIB
TEST_CASE("IDecompressStream keeps its position if it cannot rewind", "[express]") {
  std::string data = make_data();
  std::ostringstream compressed;
  {
    OCompressStream out(&compressed, false);
    out.write(data.data(), data.size());
  }

  UnseekableBuf buf(compressed.str());
  std::istream source(&buf);
  IDecompressStream in(&source, false);
  std::string result(data.size(), '\0');
  in.read(&result[0], 10);

  in.seekg(0);
  CHECK(in.fail());
  in.clear();
  CHECK((std::streamoff)in.tellg() == 10);

  in.read(&result[10], data.size() - 10);
  CHECK(result == data);
}

TEST_CASE("IDecompressStream can rewind", "[express]") {
  std::string data = make_data();
  std::stringstream compressed;
  {
    OCompressStream out(&compressed, false);
    out.write(data.data(), data.size());
  }

  IDecompressStream in(&compressed, false);
  std::string result(data.size(), '\0');
  in.read(&result[0], 10);

  in.seekg(0);
  CHECK(in.good());
  in.read(&result[0], data.size());
  CHECK(result == data);
}
#endif  // HAVE_ZLIB

#ifdef HAVE_OPENSSL
TEST_CASE("IDecryptStream keeps its position if it cannot rewind", "[express]") {
  std::string data = make_data();
  std::ostringstream encrypted;
  {
    OEncryptStream out(&encrypted, false, "password");
    out.write(data.data(), data.size());
  }

  UnseekableBuf buf(encrypted.str());
  std::istream source(&buf);
  IDecryptStream in(&source, false, "password");
  std::string result(data.size(), '\0');
  in.read(&result[0], 10);

  in.seekg(0);
  CHECK(in.fail());
  in.clear();

  in.read(&result[10], data.size() - 10);
  CHECK(result == data);
}

TEST_CASE("IDecryptStream can rewind", "[express]") {
  std::string data = make_data();
  std::stringstream encrypted;
  {
    OEncryptStream out(&encrypted, false, "password");
    out.write(data.data(), data.size());
  }

  IDecryptStream in(&encrypted, false, "password");
  std::string result(data.size(), '\0');
  in.read(&result[0], 10);

  in.seekg(0);
  CHECK(in.good());
  in.read(&result[0], data.size());
  CHECK(result == data);
}
#endif  // HAVE_OPENSSL
