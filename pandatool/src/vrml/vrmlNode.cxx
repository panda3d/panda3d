/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file vrmlNode.cxx
 * @author drose
 * @date 1999-06-23
 */

#include "vrmlNode.h"
#include "vrmlParser.h"

#include "indent.h"
#include "pnotify.h"

VrmlNode::
VrmlNode(const VrmlNodeType *type) {
  _type = type;
  _use_count = 0;
}

VrmlNode::
~VrmlNode() {
}


// An empty value of each kind, returned by get_value() for a field that is
// missing or has another type.
static MFArray empty_array;

static VrmlFieldValue
make_empty_mf_value() {
  VrmlFieldValue value;
  memset(&value, 0, sizeof(value));
  value._mf = &empty_array;
  return value;
}

static const VrmlFieldValue empty_mf_value = make_empty_mf_value();
static const VrmlFieldValue empty_sf_value = VrmlFieldValue();

static bool
is_mf_type(int type) {
  switch (type) {
  case MFCOLOR:
  case MFFLOAT:
  case MFINT32:
  case MFROTATION:
  case MFSTRING:
  case MFVEC2F:
  case MFVEC3F:
  case MFNODE:
    return true;
  default:
    return false;
  }
}

/**
 * Returns the value of the indicated field, or its default value if the node
 * does not set it.  If the node's type has no field of that name declared
 * with the indicated type, prints an error and returns an empty value of that
 * type, so that the caller never reads the value as the wrong union member.
 */
const VrmlFieldValue &VrmlNode::
get_value(const char *field_name, int type) const {
  bool is_mf = is_mf_type(type);

  Fields::const_iterator fi;
  for (fi = _fields.begin(); fi != _fields.end(); ++fi) {
    if (strcmp((*fi)._type->name, field_name) == 0) {
      if ((*fi)._type->type == type &&
          (!is_mf || (*fi)._value._mf != nullptr)) {
        return ((*fi)._value);
      }
      break;
    }
  }

  // That field was not defined.  Get the default value.
  if (_type != nullptr) {
    const VrmlNodeType::NameTypeRec *field = _type->hasField(field_name);
    if (field != nullptr && field->type == type &&
        (!is_mf || field->dflt._mf != nullptr)) {
      return field->dflt;
    }
  }

  std::cerr << "No field " << field_name << " of the expected type defined for type "
            << (_type != nullptr ? _type->getName() : "(unknown)") << "\n";
  return is_mf ? empty_mf_value : empty_sf_value;
}

void VrmlNode::
output(std::ostream &out, int indent_level) const {
  out << (_type != nullptr ? _type->getName() : "Unknown") << " {\n";
  Fields::const_iterator fi;
  for (fi = _fields.begin(); fi != _fields.end(); ++fi) {
    indent(out, indent_level + 2) << (*fi)._type->name << " ";
    output_value(out, (*fi)._value, (*fi)._type->type, indent_level + 2) << "\n";
  }
  indent(out, indent_level) << "}";
}


void Declaration::
output(std::ostream &out, int indent) const {
  VrmlFieldValue v;
  v._sfnode = _node;
  output_value(out, v, SFNODE, indent);
}

std::ostream &operator << (std::ostream &out, const VrmlScene &scene) {
  VrmlScene::const_iterator si;
  for (si = scene.begin(); si != scene.end(); ++si) {
    out << (*si) << "\n";
  }

  return out;
}
