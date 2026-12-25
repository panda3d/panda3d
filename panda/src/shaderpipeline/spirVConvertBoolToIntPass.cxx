/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file spirVConvertBoolToIntPass.cxx
 * @author rdb
 * @date 2024-10-14
 */

#include "spirVConvertBoolToIntPass.h"
#include "spirVInstructionCursor.h"

/**
 *
 */
void SpirVConvertBoolToIntPass::
run(SpirVModule &module) {
  size_t num_declarations = module.get_num_declarations();
  for (size_t i = 0; i < num_declarations; ++i) {
    Instruction op = module.get_declaration(i);
    if (op.opcode == spv::OpVariable) {
      Id var_id(op.args[1]);
      spv::StorageClass storage_class = (spv::StorageClass)op.args[2];
      if (storage_class == spv::StorageClassUniformConstant) {
        const ShaderType *type = module.resolve_type(var_id);
        if (type == nullptr) {
          continue;
        }
        const ShaderType *new_type = type->replace_scalar_type(ShaderType::ST_bool, ShaderType::ST_int);
        if (type != new_type) {
          Id pointer_type_id = module.define_pointer_type(new_type, storage_class);

          Instruction *decl = module.find_declaration(var_id);
          nassertv(decl != nullptr);
          decl->args[0] = pointer_type_id;
          module.record_result(*decl, Id());
          _pointer_ids.insert(var_id);
        }
      }
    }
  }

  for (Function &function : module.modify_functions()) {
    SpirVInstructionCursor cursor(module, function);
    while (cursor.next()) {
      Instruction &op = *cursor;
      switch (op.opcode) {
      case spv::OpAccessChain:
      case spv::OpInBoundsAccessChain:
        if (_pointer_ids.count(Id(op.args[2]))) {
          // Replace the access chain result type.
          Id pointer_type_id(op.args[0]);
          const ShaderType *type = module.resolve_type(pointer_type_id);
          const ShaderType *new_type = type->replace_scalar_type(ShaderType::ST_bool, ShaderType::ST_int);
          if (type != new_type) {
            op.args[0] = module.define_pointer_type(new_type, module.get_storage_class(pointer_type_id));
            module.record_result(op, function.id);
            _pointer_ids.insert(Id(op.args[1]));
          }
        }
        break;

      case spv::OpLoad:
        if (_pointer_ids.count(Id(op.args[2]))) {
          // Load the int, then compare it with the null constant to produce the
          // desired bool.  Note that this may be an aggregate containing ints.
          Id type_id(op.args[0]);
          Id var_id(op.args[2]);
          cursor.replace([&](SpirVBuilder &builder) -> Id {
            Id temp = builder.op_load(var_id);
            Id into = builder.allocate_id();
            r_convert_to_bool(builder, type_id, into, temp);
            return into;
          });
        }
        break;

      case spv::OpStore:
        // Can't happen; we can't store to a UniformConstant.
        nassertd(!_pointer_ids.count(Id(op.args[0]))) continue;
        /*if (_pointer_ids.count(op.args[0])) {
          // First convert to int.
          nassertr(resolve_type(get_type_id(op.args[1])) == ShaderType::bool_type, false);
          op.args[1] = op_select(op.args[1], define_int_constant(1), define_int_constant(0));
          op.args[0] = get_type_id(op.args[0]);
          return true;
        }*/
        break;

      case spv::OpCopyObject:
      case spv::OpExpectKHR:
        // This clones a pointer or object verbatim, so keep following the chain.
        if (_pointer_ids.count(Id(op.args[2]))) {
          op.args[0] = module.get_type_id(Id(op.args[2]));
          module.record_result(op, function.id);
          _pointer_ids.insert(Id(op.args[1]));
        }
        break;

      default:
        break;
      }
    }
  }
}

/**
 * Recursively convert the ints to bools in the given object.
 */
void SpirVConvertBoolToIntPass::
r_convert_to_bool(SpirVBuilder &builder, Id to_type_id, Id to_id, Id from_id) {
  SpirVModule &module = builder.get_module();
  const ShaderType *to_type = module.resolve_type(to_type_id);

  if (const ShaderType::Array *array_type = to_type->as_array()) {
    const ShaderType *element_type = array_type->get_element_type();
    Id element_type_id = module.define_type(element_type);

    pvector<uint32_t> args({to_type_id, to_id});
    for (uint32_t i = 0; i < array_type->get_num_elements(); ++i) {
      Id temp = builder.op_composite_extract(from_id, {i});
      Id into = builder.allocate_id();
      r_convert_to_bool(builder, element_type_id, into, temp);
      args.push_back(into);
    }

    builder.insert(spv::OpCompositeConstruct, args.data(), args.size());
  }
  else if (const ShaderType::Struct *struct_type = to_type->as_struct()) {
    pvector<uint32_t> args({to_type_id, to_id});

    for (uint32_t i = 0; i < struct_type->get_num_members(); ++i) {
      const ShaderType::Struct::Member &member = struct_type->get_member(i);

      Id temp = builder.op_composite_extract(from_id, {i});

      if (member.type->contains_scalar_type(ShaderType::ST_bool)) {
        Id into = builder.allocate_id();
        r_convert_to_bool(builder, module.define_type(member.type), into, temp);
        temp = into;
      }

      args.push_back(temp);
    }

    builder.insert(spv::OpCompositeConstruct, args.data(), args.size());
  }
  else {
    const ShaderType *from_type = module.resolve_type(module.get_type_id(from_id));
    Id null = module.define_null_constant(from_type);
    builder.insert(spv::OpINotEqual, {to_type_id, to_id, from_id, null});
  }
}
