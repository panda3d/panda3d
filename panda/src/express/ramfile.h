/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file ramfile.h
 * @author mike
 * @date 1997-01-09
 */

#ifndef RAMFILE_H
#define RAMFILE_H

#include "pandabase.h"
#include "referenceCount.h"
#include "extension.h"
#include "vector_uchar.h"

/**
 * An in-memory buffer specifically designed for downloading files to memory.
 */
class EXPCL_PANDA_EXPRESS Ramfile {
PUBLISHED:
  INLINE Ramfile();
  INLINE explicit Ramfile(const vector_uchar &data);

  INLINE void seek(size_t pos);
  INLINE size_t tell() const;
  PY_EXTENSION(PyObject *read(size_t length));
  PY_EXTENSION(PyObject *readline());
  PY_EXTENSION(PyObject *readlines());

  PY_EXTENSION(PyObject *get_data() const);
  INLINE size_t get_data_size() const;
  INLINE void clear();

  PY_EXTENSION(PyObject *__getstate__() const);
  PY_EXTENSION(void __setstate__(PyObject *state));
public:
  std::string read(size_t length);
  std::string readline();
  INLINE const std::string &get_data() const;

  size_t _pos;
  std::string _data;

  friend class Extension<Ramfile>;
};

#include "ramfile.I"

#endif // !RAMFILE_H
