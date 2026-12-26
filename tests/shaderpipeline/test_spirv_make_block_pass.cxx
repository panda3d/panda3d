/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file test_spirv_make_block_pass.cxx
 * @author rdb
 * @date 2026-07-02
 */

#include "spirVMakeBlockPass.h"

#include "spirv_test_utils.h"
#include "catch_amalgamated.hpp"

TEST_CASE("SpirVMakeBlockPass gathers variables into a block", "[shaderpipeline]") {
  // uniform float a; uniform vec4 b;  main() loads both.
  SpirVModule module = make_module();
  const ShaderType *vec4_type =
    ShaderType::register_type(ShaderType::Vector(ShaderType::ST_float, 4));

  Id id_var_a = module.define_variable(ShaderType::FLOAT, spv::StorageClassUniformConstant);
  module.set_name(id_var_a, "a");
  Id id_var_b = module.define_variable(vec4_type, spv::StorageClassUniformConstant);
  module.set_name(id_var_b, "b");

  {
    SpirVBuilder builder = make_entry_point(module, spv::ExecutionModelFragment);
    builder.op_load(id_var_a);
    builder.op_load(id_var_b);
    builder.op_return();
  }

  InstructionStream stream = module.emit();
  REQUIRE(stream.validate());

  ShaderType::Struct struct_type;
  struct_type.add_member(ShaderType::FLOAT, "a");
  struct_type.add_member(vec4_type, "b");
  const ShaderType::Struct *block_type =
    ShaderType::register_type(std::move(struct_type));

  SpirVTransformer transformer(stream);
  SpirVMakeBlockPass pass(block_type, {id_var_a, id_var_b}, spv::StorageClassUniform, 1, 2);
  transformer.run(pass);
  CHECK(transformer.get_module().validate());

  InstructionStream result = transformer.get_result();

  // The loose variables are gone, replaced by a single block variable.
  CHECK(!has_variable(result, id_var_a));
  CHECK(!has_variable(result, id_var_b));
  REQUIRE(pass._block_var_id != 0);
  CHECK(has_variable(result, pass._block_var_id));

  const SpirVModule &out_module = transformer.get_module();
  CHECK(out_module.resolve_type(pass._block_var_id) == block_type);
  CHECK(out_module.get_storage_class(pass._block_var_id) == spv::StorageClassUniform);

  // Each load now goes through an access chain into the block.
  CHECK(count_op(result, spv::OpAccessChain) == 2);
}

TEST_CASE("SpirVMakeBlockPass handles pointers derived from other pointers", "[shaderpipeline]") {
  // uniform vec4 a[3];  main() loads a[1][2] through two access chains, and
  // again through copies of the pointers.
  SpirVModule module = make_module();
  const ShaderType *vec4_type =
    ShaderType::register_type(ShaderType::Vector(ShaderType::ST_float, 4));
  const ShaderType *array_type =
    ShaderType::register_type(ShaderType::Array(vec4_type, 3));

  Id id_var = module.define_variable(array_type, spv::StorageClassUniformConstant);
  module.set_name(id_var, "a");
  Id id_const_1 = module.define_int_constant(1);
  Id id_const_2 = module.define_int_constant(2);

  Id id_outer, id_inner, id_var_copy, id_copy_outer, id_outer_copy, id_copy_inner;
  {
    SpirVBuilder builder = make_entry_point(module, spv::ExecutionModelFragment);
    auto copy_pointer = [&](Id id) {
      Id copy_id = module.allocate_id();
      builder.insert(spv::OpCopyObject, {module.get_type_id(id), copy_id, id});
      return copy_id;
    };

    id_outer = builder.op_access_chain(id_var, {id_const_1});
    id_inner = builder.op_access_chain(id_outer, {id_const_2});
    builder.op_load(id_inner);

    // Copy of the variable itself.
    id_var_copy = copy_pointer(id_var);
    id_copy_outer = builder.op_access_chain(id_var_copy, {id_const_1});
    builder.op_load(id_copy_outer);

    // Copy of an access chain.
    id_outer_copy = copy_pointer(id_outer);
    id_copy_inner = builder.op_access_chain(id_outer_copy, {id_const_2});
    builder.op_load(id_copy_inner);
    builder.op_return();
  }

  InstructionStream stream = module.emit();
  REQUIRE(stream.validate());

  ShaderType::Struct struct_type;
  struct_type.add_member(array_type, "a");
  const ShaderType::Struct *block_type =
    ShaderType::register_type(std::move(struct_type));

  SpirVTransformer transformer(stream);
  SpirVMakeBlockPass pass(block_type, {id_var}, spv::StorageClassUniform, 1, 2);
  transformer.run(pass);

  const SpirVModule &out_module = transformer.get_module();
  CHECK(out_module.validate());

  for (Id id : {id_outer, id_inner, id_var_copy, id_copy_outer, id_outer_copy, id_copy_inner}) {
    CHECK(out_module.get_storage_class(out_module.get_type_id(id)) == spv::StorageClassUniform);
  }

  // Only the chain directly based on the variable gained a member index.
  InstructionStream result = transformer.get_result();
  for (Instruction op : result) {
    if (op.opcode == spv::OpAccessChain) {
      if (op.args[1] == id_outer) {
        CHECK(op.args[2] == pass._block_var_id);
        CHECK(op.nargs == 5);
      }
      else if (op.args[1] == id_inner) {
        CHECK(op.args[2] == id_outer);
        REQUIRE(op.nargs == 4);
        CHECK(op.args[3] == id_const_2);
      }
    }
  }
}
