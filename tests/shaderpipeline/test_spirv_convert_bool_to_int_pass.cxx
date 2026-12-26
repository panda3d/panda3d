/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file test_spirv_convert_bool_to_int_pass.cxx
 * @author rdb
 * @date 2026-12-26
 */

#include "spirVConvertBoolToIntPass.h"
#include "spirVMakeBlockPass.h"

#include "spirv_test_utils.h"
#include "catch_amalgamated.hpp"

static const ShaderType *
make_bvec(uint32_t num_components) {
  return ShaderType::register_type(ShaderType::Vector(ShaderType::ST_bool, num_components));
}

static const ShaderType *
make_ivec(uint32_t num_components) {
  return ShaderType::register_type(ShaderType::Vector(ShaderType::ST_int, num_components));
}

TEST_CASE("SpirVConvertBoolToIntPass converts scalars and vectors", "[shaderpipeline]") {
  // uniform <bool/bvec3> u;  main() { <bool/bvec3> l = u; }
  bool is_vector = GENERATE(false, true);
  const ShaderType *type = is_vector ? make_bvec(3) : ShaderType::BOOL;
  const ShaderType *int_type = is_vector ? make_ivec(3) : ShaderType::INT;

  SpirVModule module = make_module();
  Id id_var = module.define_variable(type, spv::StorageClassUniformConstant);
  module.set_name(id_var, "u");

  Id id_value;
  {
    SpirVBuilder builder = make_entry_point(module);
    id_value = builder.op_load(id_var);
    builder.op_select(id_value, id_value, id_value);
    builder.op_return();
  }

  InstructionStream stream = module.emit();
  REQUIRE(stream.validate());

  SpirVTransformer transformer(stream);
  transformer.run(SpirVConvertBoolToIntPass());
  CHECK(transformer.get_module().validate());

  // The variable is now an int, but the id of the loaded value is still a bool.
  CHECK(transformer.get_module().resolve_type(id_var) == int_type);
  CHECK(transformer.get_module().resolve_type(id_value) == type);
  CHECK(transformer.get_module().get_name(id_var) == "u");

  InstructionStream result = transformer.get_result();
  CHECK(count_op(result, spv::OpLoad) == 1);
  REQUIRE(count_op(result, spv::OpINotEqual) == 1);
  CHECK(find_op(result, spv::OpINotEqual).args[1] == id_value);
}

TEST_CASE("SpirVConvertBoolToIntPass leaves non-bool uniforms alone", "[shaderpipeline]") {
  SpirVModule module = make_module();
  Id id_var = module.define_variable(ShaderType::FLOAT, spv::StorageClassUniformConstant);
  {
    SpirVBuilder builder = make_entry_point(module);
    builder.op_load(id_var);
    builder.op_return();
  }

  InstructionStream stream = module.emit();
  REQUIRE(stream.validate());

  SpirVTransformer transformer(stream);
  transformer.run(SpirVConvertBoolToIntPass());
  CHECK(transformer.get_module().validate());
  CHECK(transformer.get_module().resolve_type(id_var) == ShaderType::FLOAT);

  InstructionStream result = transformer.get_result();
  CHECK(count_op(result, spv::OpTypeInt) == 0);
  CHECK(count_op(result, spv::OpINotEqual) == 0);
}

TEST_CASE("SpirVConvertBoolToIntPass converts aggregates", "[shaderpipeline]") {
  // struct Inner { float f; };
  // struct S { float f; bool b; bvec2 v[2]; Inner inner; };
  // uniform S u;
  ShaderType::Struct inner_struct;
  inner_struct.add_member(ShaderType::FLOAT, "f");
  const ShaderType *inner_type = ShaderType::register_type(std::move(inner_struct));

  auto make_struct = [&](const ShaderType *scalar, const ShaderType *vec2) {
    ShaderType::Struct s;
    s.add_member(ShaderType::FLOAT, "f");
    s.add_member(scalar, "b");
    s.add_member(ShaderType::register_type(ShaderType::Array(vec2, 2)), "v");
    s.add_member(inner_type, "inner");
    return ShaderType::register_type(std::move(s));
  };
  const ShaderType *type = make_struct(ShaderType::BOOL, make_bvec(2));
  const ShaderType *int_type = make_struct(ShaderType::INT, make_ivec(2));

  SpirVModule module = make_module();

  Id id_var = module.define_variable(type, spv::StorageClassUniformConstant);
  module.set_name(id_var, "u");

  Id id_value;

  SECTION("loading the whole struct") {
    // Copy it to a local, so that the type has to match exactly.
    SpirVBuilder builder = make_entry_point(module);
    Id id_local = builder.allocate_id();
    builder.insert(spv::OpVariable,
      {module.define_pointer_type(type, spv::StorageClassFunction),
       id_local, spv::StorageClassFunction});
    id_value = builder.op_load(id_var);
    builder.op_store(id_local, id_value);
    builder.op_return();
  }

  SECTION("loading through access chains") {
    SpirVBuilder builder = make_entry_point(module);
    Id id_one = module.define_int_constant(1);
    Id id_two = module.define_int_constant(2);
    id_value = builder.op_load(builder.op_access_chain(id_var, {id_two, id_one, id_one}));
    builder.op_load(builder.op_access_chain(id_var, {id_two, id_one}));
    builder.op_load(builder.op_access_chain(id_var, {id_two}));
    builder.op_load(builder.op_access_chain(id_var, {id_one}));

    // These do not contain any bools.
    builder.op_load(builder.op_access_chain(id_var, {module.define_int_constant(0)}));
    builder.op_load(builder.op_access_chain(id_var, {module.define_int_constant(3)}));
    builder.op_return();
  }

  SECTION("loading through access chains based on other access chains") {
    SpirVBuilder builder = make_entry_point(module);
    Id id_one = module.define_int_constant(1);
    Id id_two = module.define_int_constant(2);
    Id id_array = builder.op_access_chain(id_var, {id_two});
    Id id_element = builder.op_access_chain(id_array, {id_one});
    Id id_component = builder.op_access_chain(id_element, {id_one});
    id_value = builder.op_load(id_component);
    builder.op_load(id_element);
    builder.op_load(id_array);
    builder.op_return();
  }

  const ShaderType *value_type = module.resolve_type(id_value);

  InstructionStream stream = module.emit();
  REQUIRE(stream.validate());

  SpirVTransformer transformer(stream);
  transformer.run(SpirVConvertBoolToIntPass());
  CHECK(transformer.get_module().validate());
  CHECK(transformer.get_module().resolve_type(id_var) == int_type);
  CHECK(transformer.get_module().resolve_type(id_value) == value_type);

  // It must now be possible to put it in a uniform block.
  ShaderType::Struct block;
  block.add_member(int_type, "u");
  const ShaderType *block_type = ShaderType::register_type(std::move(block));
  transformer.run(SpirVMakeBlockPass(block_type->as_struct(), {id_var},
                                     spv::StorageClassUniform, 0, 0));
  CHECK(transformer.get_module().validate());
  CHECK(transformer.get_module().resolve_type(id_value) == value_type);
}
