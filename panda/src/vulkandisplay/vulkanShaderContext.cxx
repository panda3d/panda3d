/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file vulkanShaderContext.cxx
 * @author rdb
 * @date 2016-02-18
 */

#include "vulkanShaderContext.h"
#include "vulkanBufferContext.h"
#include "vulkanTextureContext.h"
#include "spirVTransformer.h"
#include "spirVConvertBoolToIntPass.h"
#include "spirVHoistStructResourcesPass.h"
#include "spirVInjectAlphaTestPass.h"
#include "spirVInjectVertexTransformPass.h"
#include "spirVMakeBlockPass.h"
#include "spirVRemoveUnusedVariablesPass.h"
#include "spirVReplaceVariableTypePass.h"

#include "depthOffsetAttrib.h"

static PStatCollector _update_tattr_descriptor_set_pcollector("Draw:Update Descriptor Sets:TextureAttrib");
static PStatCollector _update_sattr_descriptor_set_pcollector("Draw:Update Descriptor Sets:ShaderAttrib");

TypeHandle VulkanShaderContext::_type_handle;

/**
 * Converts a list of parameter ids to the type expected by the SPIR-V passes.
 */
static pvector<SpirVId>
to_spirv_ids(const pvector<uint32_t> &ids) {
  pvector<SpirVId> result;
  result.reserve(ids.size());
  for (uint32_t id : ids) {
    result.push_back(SpirVId(id));
  }
  return result;
}

/**
 * Constructs a shader context.  Follow this up with calls to fill in the
 * module array.
 */
VulkanShaderContext::
VulkanShaderContext(Shader *shader) :
  ShaderContext(shader),
  _modules{VK_NULL_HANDLE},
  _compute_dispatch_pcollector(GraphicsStateGuardian::_compute_dispatch_pcollector, shader->get_debug_name()) {

  _matrix_cache = pvector<LMatrix4>(shader->_matrix_cache_desc.size(), LMatrix4::ident_mat());
  _matrix_cache_deps = shader->_matrix_cache_deps;

  int next_unused_location = 0;
  for (const Shader::VertexInputBinding &bind : _shader->_vertex_inputs) {
    if (bind._name == InternalName::get_color()) {
      _uses_vertex_color = true;
    }

    // Figure out which format we should use for the binding when nothing is
    // present - just needs to match scalar type
    VkFormat null_format = VK_FORMAT_R32_SFLOAT;
    ShaderType::ScalarType scalar_type;
    uint32_t dim[3];
    if (bind._id._type->as_scalar_type(scalar_type, dim[0], dim[1], dim[2])) {
      switch (scalar_type) {
      case ShaderType::ST_float:
      case ShaderType::ST_unknown:
        null_format = VK_FORMAT_R32_SFLOAT;
        break;

      case ShaderType::ST_double:
        null_format = VK_FORMAT_R64_SFLOAT;
        break;

      case ShaderType::ST_uint:
      case ShaderType::ST_bool:
        null_format = VK_FORMAT_R32_UINT;
        break;

      case ShaderType::ST_int:
        null_format = VK_FORMAT_R32_SINT;
        break;
      }
    }
    _vertex_inputs.push_back({bind._name, bind._id._location, false, null_format});

    int num_locations = bind._id._type->get_num_interface_locations();
    next_unused_location =
      std::max(next_unused_location, (int)bind._id._location + num_locations);
  }

  if ((shader->_module_mask & (1u << (uint32_t)Shader::Stage::VERTEX)) != 0u &&
      hardware_animated_vertices) {
    for (const VertexInput &input : _vertex_inputs) {
      if (input._name == InternalName::get_transform_index()) {
        _transform_index_location = input._location;
      }
      else if (input._name == InternalName::get_transform_weight()) {
        _transform_weight_location = input._location;
      }
      else if (input._name == InternalName::get_vertex()) {
        //XXX rdb: whether and how a column should be transformed actually
        // depends on the Contents setting in the GeomVertexFormat.
        // But that would mean that we might need to recompile the shader
        // based on the format, which sounds like a lot of effort to support
        // a rather obscure use case.
        _anim_attrib_locations |= (1u << input._location);
        _anim_point_attrib_locations |= (1u << input._location);
      }
      else if (input._name == InternalName::get_normal() ||
               input._name == InternalName::get_tangent() ||
               input._name == InternalName::get_binormal() ||
               input._name->get_parent() == InternalName::get_tangent() ||
               input._name->get_parent() == InternalName::get_binormal()) {
        _anim_attrib_locations |= (1u << input._location);
      }
    }

    if (_anim_attrib_locations != 0u) {
      if (_transform_index_location < 0) {
        _transform_index_location = next_unused_location++;
        _vertex_inputs.push_back({InternalName::get_transform_index(), _transform_index_location, true, VK_FORMAT_R32_UINT});
      }
      if (_transform_weight_location < 0) {
        _transform_weight_location = next_unused_location++;
        _vertex_inputs.push_back({InternalName::get_transform_weight(), _transform_weight_location, true, VK_FORMAT_R32G32B32A32_SFLOAT});
      }
    }
  }
}

/**
 *
 */
void VulkanShaderContext::
destroy_modules(VkDevice device) {
  for (size_t i = 0; i <= (size_t)Shader::Stage::COMPUTE; ++i) {
    if (_modules[i] != VK_NULL_HANDLE) {
      vkDestroyShaderModule(device, _modules[i], nullptr);
      _modules[i] = VK_NULL_HANDLE;
    }
  }

  for (size_t i = 0; i < sizeof(_alpha_test_modules) / sizeof(VkShaderModule); ++i) {
    if (_alpha_test_modules[i] != VK_NULL_HANDLE) {
      vkDestroyShaderModule(device, _alpha_test_modules[i], nullptr);
      _alpha_test_modules[i] = VK_NULL_HANDLE;
    }
  }
}

/**
 * Creates the shader modules.
 */
bool VulkanShaderContext::
create_modules(VulkanGraphicsStateGuardian *gsg) {
  // Compose a struct type for all the mat inputs, also gathering ones that
  // should go into a separate push constant block.  This will become a new
  // uniform block in the shader that replaces the regular uniforms.
  pvector<const InternalName *> push_constant_params({nullptr, nullptr});
  pvector<const InternalName *> shader_input_block_params;
  pvector<const InternalName *> other_state_block_params;

  // Keep track of which parameters may need to be instanced.
  pmap<const InternalName *, std::pair<bool, bool> > model_matrices;

  // Abuse the var id field in the access chain to store the parameter index.
  // Later we replace it with the id, because the id is unique per-module.
  pvector<AccessChain> tattr_set_params;
  pvector<AccessChain> lattr_set_params;
  pvector<AccessChain> sattr_set_params;

  ShaderType::Struct shader_input_block_struct;
  ShaderType::Struct other_state_block_struct;
  bool replace_bools = false;
  bool convert_color_scale = false;
  uint32_t push_constant_stages = 0;

  for (size_t pi = 0; pi < _shader->_parameters.size(); ++pi) {
    const Shader::Parameter &param = _shader->_parameters[pi];
    if (param._binding == nullptr) {
      continue;
    }

    AccessChain chain(SpirVId((uint32_t)pi));
    pmap<AccessChain, Descriptor> descriptors;
    int num_resources = 0;
    const ShaderType *remaining_type = r_extract_resources(param, chain, descriptors, param._type, num_resources);

    if (num_resources > 0) {
      int state_dep = param._binding->get_state_dep();
      if (state_dep & Shader::D_texture) {
        for (auto &item : descriptors) {
          tattr_set_params.push_back(item.first);
          _tattr_descriptors.push_back(std::move(item.second));
        }
        _num_tattr_descriptor_elements += num_resources;
      }
      else if (state_dep & Shader::D_light) {
        for (auto &item : descriptors) {
          lattr_set_params.push_back(item.first);
        }
        _uses_lattr_descriptors = true;
      }
      else {
        for (auto &item : descriptors) {
          sattr_set_params.push_back(item.first);
          _sattr_descriptors.push_back(std::move(item.second));
        }
        _num_sattr_descriptor_elements += num_resources;
      }
    }

    if (remaining_type == nullptr) {
      // Contained only opaque types.
      continue;
    }

    if (param._binding->is_model_to_apiclip_matrix()) {
      push_constant_params[0] = param._name.p();
      push_constant_stages |= param._stage_mask;
      _projection_mat_stage_mask |= param._stage_mask;
      continue;
    }
    if (param._binding->is_color_scale()) {
      // Must be a vec3 or a vec4
      if (const ShaderType::Vector *vec_type = param._type->as_vector()) {
        if (vec_type->get_num_components() < 4) {
          // We'll have to convert this later.
          convert_color_scale = true;
        }
        push_constant_params[1] = param._name.p();
        push_constant_stages |= param._stage_mask;
        _color_scale_stage_mask |= param._stage_mask;
        continue;
      }
    }

    const ShaderType *type = remaining_type->replace_scalar_type(ShaderType::ST_bool, ShaderType::ST_int);
    if (remaining_type != type) {
      replace_bools = true;
    }
    int dep = param._binding->get_state_dep();
    if ((dep & ~(Shader::D_frame | Shader::D_shader_inputs)) == 0) {
      // Purely dependent on shader inputs, goes into separate block.
      shader_input_block_struct.add_member(type, param._name->get_name());
      shader_input_block_params.push_back(param._name.p());
      _shader_input_block._deps |= dep;
      _shader_input_block._stage_mask |= param._stage_mask;
      _shader_input_block._bindings.push_back({param._binding, shader_input_block_struct.get_member(shader_input_block_struct.get_num_members() - 1).offset});
    } else {
      // Goes into the UBO containing all other inputs.
      other_state_block_struct.add_member(type, param._name->get_name());
      other_state_block_params.push_back(param._name.p());
      _other_state_block._deps |= dep;
      _other_state_block._stage_mask |= param._stage_mask;
      _other_state_block._bindings.push_back({param._binding, other_state_block_struct.get_member(other_state_block_struct.get_num_members() - 1).offset});
    }

    // We may need to instance this input.
    bool inverse, transpose;
    if ((param._stage_mask & (1 << (int)Shader::Stage::VERTEX)) != 0 &&
        param._binding->has_modelview_matrix(inverse, transpose)) {
      model_matrices[param._name] = std::make_pair(inverse, transpose);
    }
  }

  const ShaderType *shader_input_block_type = nullptr;
  if (shader_input_block_struct.get_num_members() > 0) {
    shader_input_block_type = ShaderType::register_type(std::move(shader_input_block_struct));
    _shader_input_block._size = shader_input_block_type->get_size_bytes();
  }

  const ShaderType *other_state_block_type = nullptr;
  if (other_state_block_struct.get_num_members() > 0) {
    other_state_block_type = ShaderType::register_type(std::move(other_state_block_struct));
    _other_state_block._size = other_state_block_type->get_size_bytes();
  }

  bool success = true;
  for (Shader::LinkedModule &linked_module : _shader->_modules) {
    CPT(ShaderModule) module = linked_module._module.get_read_pointer();
    nassertd(module != nullptr) {
      success = false;
      continue;
    }

    if (!module->is_of_type(ShaderModuleSpirV::get_class_type())) {
      vulkandisplay_cat.error()
        << "Shader modules of type " << module->get_type()
        << " are not supported in Vulkan\n";
      success = false;
      continue;
    }

    Shader::Stage stage = module->get_stage();
    if (stage == Shader::Stage::COMPUTE) {
      _bind_point = VK_PIPELINE_BIND_POINT_COMPUTE;
    }

    const ShaderModuleSpirV *spv_module = (const ShaderModuleSpirV *)module.p();

    const ShaderType::Struct *push_constant_block_type;
    if (stage == Shader::Stage::VERTEX) {
      push_constant_block_type = gsg->_vertex_push_constant_block_type;
    } else {
      push_constant_block_type = gsg->_other_push_constant_block_type;
    }
    auto push_constant_ids = spv_module->get_parameter_ids_from_names(push_constant_params);
    push_constant_ids.resize(push_constant_block_type->get_num_members(), 0u);

    auto other_state_block_ids = spv_module->get_parameter_ids_from_names(other_state_block_params);

    SpirVTransformer transformer(spv_module->_instructions);
    transformer.change_to_vulkan_conventions();

    // Determine the ids making up the inputs for the descriptor sets.
    pvector<uint32_t> tattr_set_ids(tattr_set_params.size(), 0u);
    bool needs_hoist = false;
    for (size_t i = 0; i < tattr_set_params.size(); ++i) {
      const AccessChain &chain = tattr_set_params[i];
      int index = spv_module->find_parameter(_shader->_parameters[chain._var_id]._name);
      if (index < 0) {
        continue;
      }
      if (chain.size() > 0) {
        // In a struct, need to hoist.
        needs_hoist = true;
      } else {
        tattr_set_ids[i] = spv_module->get_parameter(index).id;
      }
    }
    pvector<uint32_t> lattr_set_ids(lattr_set_params.size(), 0u);
    for (size_t i = 0; i < lattr_set_params.size(); ++i) {
      const AccessChain &chain = lattr_set_params[i];
      int index = spv_module->find_parameter(_shader->_parameters[chain._var_id]._name);
      if (index < 0) {
        continue;
      }
      if (chain.size() > 0) {
        // In a struct, need to hoist.
        needs_hoist = true;
      } else {
        lattr_set_ids[i] = spv_module->get_parameter(index).id;
      }
    }
    pvector<uint32_t> sattr_set_ids(sattr_set_params.size(), 0u);
    for (size_t i = 0; i < sattr_set_params.size(); ++i) {
      const AccessChain &chain = sattr_set_params[i];
      int index = spv_module->find_parameter(_shader->_parameters[chain._var_id]._name);
      if (index < 0) {
        continue;
      }
      if (chain.size() > 0) {
        // In a struct, need to hoist.
        needs_hoist = true;
      } else {
        sattr_set_ids[i] = spv_module->get_parameter(index).id;
      }
    }

    if (needs_hoist) {
      // Hoist resources out of structs into top-level vars / arrays.
      SpirVHoistStructResourcesPass hoist_pass(true);
      transformer.run(hoist_pass);
      transformer.run(SpirVRemoveUnusedVariablesPass());

      // Assign the remaining ids to the hoisted params.
      for (size_t i = 0; i < tattr_set_params.size(); ++i) {
        AccessChain chain = tattr_set_params[i];
        if (chain.size() > 0) {
          int index = spv_module->find_parameter(_shader->_parameters[chain._var_id]._name);
          if (index >= 0) {
            chain._var_id = SpirVId(spv_module->get_parameter(index).id);
            if (auto it = hoist_pass._hoisted_vars.find(chain);
                it != hoist_pass._hoisted_vars.end()) {
              // Check if it hasn't been removed due to being unused.
              if (transformer.get_module().get_definition_type(it->second) != SpirVModule::DT_none) {
                tattr_set_ids[i] = it->second;
              }
            }
          }
        }
      }
      for (size_t i = 0; i < lattr_set_params.size(); ++i) {
        AccessChain chain = lattr_set_params[i];
        if (chain.size() > 0) {
          int index = spv_module->find_parameter(_shader->_parameters[chain._var_id]._name);
          if (index >= 0) {
            chain._var_id = SpirVId(spv_module->get_parameter(index).id);
            if (auto it = hoist_pass._hoisted_vars.find(chain);
                it != hoist_pass._hoisted_vars.end()) {
              // Check if it hasn't been removed due to being unused.
              if (transformer.get_module().get_definition_type(it->second) != SpirVModule::DT_none) {
                lattr_set_ids[i] = it->second;
              }
            }
          }
        }
      }
      for (size_t i = 0; i < sattr_set_params.size(); ++i) {
        AccessChain chain = sattr_set_params[i];
        if (chain.size() > 0) {
          int index = spv_module->find_parameter(_shader->_parameters[chain._var_id]._name);
          if (index >= 0) {
            chain._var_id = SpirVId(spv_module->get_parameter(index).id);
            if (auto it = hoist_pass._hoisted_vars.find(chain);
                it != hoist_pass._hoisted_vars.end()) {
              // Check if it hasn't been removed due to being unused.
              if (transformer.get_module().get_definition_type(it->second) != SpirVModule::DT_none) {
                sattr_set_ids[i] = it->second;
              }
            }
          }
        }
      }
    }

    if (replace_bools) {
      transformer.run(SpirVConvertBoolToIntPass());
    }

    // Create separate entry points implementing animation and instancing.
    if (stage == Shader::Stage::VERTEX) {
      // We use a single global SSBO containing all transforms, both skinning
      // matrices and instance matrices.
      uint32_t ssbo_binding = 0;
      uint32_t ssbo_set = VulkanGraphicsStateGuardian::DS_global;

      SpirVInjectVertexTransformPass pass(true, true, ssbo_binding, ssbo_set);
      if (_anim_attrib_locations != 0u && gsg->_max_vertex_transforms > 0) {
        pass.setup_animation(_anim_attrib_locations, _anim_point_attrib_locations,
                             _transform_index_location, _transform_weight_location);
      }
      if (!model_matrices.empty()) {
        for (size_t i = 0; i < spv_module->get_num_parameters(); ++i) {
          const ShaderModule::Variable &param = spv_module->get_parameter(i);
          if (auto it = model_matrices.find(param.name); it != model_matrices.end()) {
            auto [inverse, transpose] = it->second;
            pass.mark_model_matrix(param.id, inverse, transpose);
          }
        }
      }
      transformer.run(pass);

      // This may have created a skinning transform offset, which we need to
      // convert to a push constant.
      if (pass._transform_offset_var_id != 0) {
        nassertr(push_constant_ids.size() >= 3, false);
        push_constant_ids[2] = pass._transform_offset_var_id;
        push_constant_stages |= (1u << (uint32_t)Shader::Stage::VERTEX);
      }

      if (!model_matrices.empty()) {
        // The ids of the uniforms may have changed, so remap those
        for (uint32_t &id : other_state_block_ids) {
          if (auto it = pass._matrix_vars.find(SpirVId(id)); it != pass._matrix_vars.end()) {
            id = it->second._id;
          }
        }
      }
    }

    if (push_constant_stages & (1u << (uint32_t)stage)) {
      if (convert_color_scale && push_constant_ids[1] != 0) {
        // We'll have to convert this from vec4 to whatever it is.
        const ShaderType *vec4_type = push_constant_block_type->get_member(1).type;
        transformer.run(SpirVReplaceVariableTypePass(SpirVId(push_constant_ids[1]), vec4_type, spv::StorageClassUniformConstant));
      }
      transformer.run(SpirVMakeBlockPass(push_constant_block_type,
                                         to_spirv_ids(push_constant_ids), spv::StorageClassPushConstant));
    }

    // Create UBOs and a push constant block for the uniforms.
    if (other_state_block_type != nullptr) {
      transformer.run(SpirVMakeBlockPass(other_state_block_type->as_struct(),
                                         to_spirv_ids(other_state_block_ids), spv::StorageClassUniform,
                                         0, VulkanGraphicsStateGuardian::DS_dynamic_uniforms));
    }
    if (shader_input_block_type != nullptr) {
      auto ids = spv_module->get_parameter_ids_from_names(shader_input_block_params);
      transformer.run(SpirVMakeBlockPass(shader_input_block_type->as_struct(),
                                         to_spirv_ids(ids), spv::StorageClassUniform,
                                         0, VulkanGraphicsStateGuardian::DS_shader_attrib));
    }

    // Bind the textures to the desired descriptor sets.
    if (!tattr_set_ids.empty()) {
      transformer.bind_descriptor_set(VulkanGraphicsStateGuardian::DS_texture_attrib, tattr_set_ids);
    }
    if (!lattr_set_ids.empty()) {
      transformer.bind_descriptor_set(VulkanGraphicsStateGuardian::DS_light_attrib, lattr_set_ids);
    }
    if (!sattr_set_ids.empty()) {
      if (_shader_input_block._size > 0) {
        // Make room for the uniform buffer binding.
        sattr_set_ids.insert(sattr_set_ids.begin(), 0);
      }

      transformer.bind_descriptor_set(VulkanGraphicsStateGuardian::DS_shader_attrib, sattr_set_ids);
    }

    ShaderModuleSpirV::InstructionStream instructions = transformer.get_result();
#ifndef NDEBUG
    if (!instructions.validate(SPV_ENV_VULKAN_1_0)) {
      success = false;
      break;
    }
#endif

    if (vulkandisplay_cat.is_spam()) {
      std::ostream &out = vulkandisplay_cat.spam()
        << "SPIR-V " << stage << " binary "
        << module->get_source_filename()
        << " disassembly after final transforms:\n";

      instructions.disassemble(out);
    }

    VkShaderModuleCreateInfo module_info;
    module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    module_info.pNext = nullptr;
    module_info.flags = 0;
    module_info.codeSize = instructions.get_data_size() * 4;
    module_info.pCode = (const uint32_t *)instructions.get_data();

    VkResult err;
    err = vkCreateShaderModule(gsg->_device, &module_info, nullptr, &_modules[(size_t)stage]);
    if (err) {
      vulkan_error(err, "Failed to create shader module");
      success = false;
    }

    if (stage == Shader::Stage::FRAGMENT &&
        !_shader->_subsumes_alpha_test) {
      // Set us up to easily create versions of the shader for various alpha
      // testing modes.
      SpirVInjectAlphaTestPass pass(SpirVInjectAlphaTestPass::M_greater, 0, true);
      transformer.run(pass);
      if (!pass._compare_op_ids.empty()) {
        _alpha_test_code = transformer.get_result();

        // Locate the injected comparisons (there is one for every return
        // statement), so that we can easily change their opcodes later.
        for (ShaderModuleSpirV::Instruction op : _alpha_test_code) {
          if (op.opcode >= spv::OpFOrdEqual &&
              op.opcode <= spv::OpFUnordGreaterThanEqual &&
              std::find(pass._compare_op_ids.begin(), pass._compare_op_ids.end(),
                        SpirVId(op.args[1])) != pass._compare_op_ids.end()) {
            // The opcode is in the word preceding the arguments.
            _alpha_test_compare_op_offsets.push_back((op.args - 1) - _alpha_test_code.get_data());
          }
        }
        nassertd(_alpha_test_compare_op_offsets.size() == pass._compare_op_ids.size()) {}
      }
    }
  }

  if (!success) {
    for (size_t i = 0; i <= (size_t)Shader::Stage::COMPUTE; ++i) {
      if (_modules[i] != VK_NULL_HANDLE) {
        vkDestroyShaderModule(gsg->_device, _modules[i], nullptr);
        _modules[i] = VK_NULL_HANDLE;
      }
    }
  }

  return success;
}

/**
 * Returns the module for the given stage, or VK_NULL_HANDLE.
 */
VkShaderModule VulkanShaderContext::
get_fragment_module(VkDevice device, RenderAttrib::PandaCompareFunc alpha_test_mode) {
  if (alpha_test_mode == RenderAttrib::M_none ||
      alpha_test_mode == RenderAttrib::M_always ||
      _alpha_test_compare_op_offsets.empty()) {
    return _modules[(size_t)Shader::Stage::FRAGMENT];
  }

  size_t i = alpha_test_mode - RenderAttrib::M_never;
  VkShaderModule module = _alpha_test_modules[i];
  if (module != VK_NULL_HANDLE) {
    return module;
  }

  if (vulkandisplay_cat.is_debug()) {
    vulkandisplay_cat.debug()
      << "Modifying fragment module for shader " << _shader->get_filename()
      << " for alpha test mode " << alpha_test_mode << "\n";
  }

  // Creating a special case for handling M_never isn't worth it, because it's
  // pretty much a useless mode, so we instead only pass it if it compares as
  // equal to NaN, which nothing ever will.
  static const uint32_t opcodes[] {
    (5u << spv::WordCountShift) | spv::OpFUnordNotEqual, // M_never
    (5u << spv::WordCountShift) | spv::OpFOrdGreaterThanEqual, // M_less
    (5u << spv::WordCountShift) | spv::OpFUnordNotEqual, // M_equal
    (5u << spv::WordCountShift) | spv::OpFOrdGreaterThan, // M_less_equal
    (5u << spv::WordCountShift) | spv::OpFOrdLessThanEqual, // M_greater
    (5u << spv::WordCountShift) | spv::OpFOrdEqual, // M_not_equal
    (5u << spv::WordCountShift) | spv::OpFOrdLessThan, // M_greater_equal
  };

  uint32_t *code = (uint32_t *)_alpha_test_code.get_data();
  for (size_t offset : _alpha_test_compare_op_offsets) {
    nassertr(offset < _alpha_test_code.get_data_size(), VK_NULL_HANDLE);
    uint32_t current_op = code[offset];
    nassertr(current_op >= ((5u << spv::WordCountShift) | spv::OpFOrdEqual) &&
             current_op <= ((5u << spv::WordCountShift) | spv::OpFUnordGreaterThanEqual), VK_NULL_HANDLE);
    code[offset] = opcodes[i];
  }

  VkShaderModuleCreateInfo module_info;
  module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  module_info.pNext = nullptr;
  module_info.flags = 0;
  module_info.codeSize = _alpha_test_code.get_data_size() * 4;
  module_info.pCode = code;

  VkResult err;
  err = vkCreateShaderModule(device, &module_info, nullptr, &module);
  if (err) {
    vulkan_error(err, "Failed to create shader module with injected alpha test");
    return VK_NULL_HANDLE;
  }

  _alpha_test_modules[i] = module;
  return module;
}

/**
 * Collects the resources from the given parameter and adds them to the
 * descriptor table.
 * Returns the type with the resources removed (or nullptr if it was just
 * resources).
 */
const ShaderType *VulkanShaderContext::
r_extract_resources(const Shader::Parameter &param, const AccessChain &chain,
                    pmap<AccessChain, Descriptor> &descriptors,
                    const ShaderType *type, int &resource_index) {

  if (const ShaderType::Array *array_type = type->as_array()) {
    // Recurse.
    const ShaderType *element_type = array_type->get_element_type();
    const ShaderType *new_element_type = nullptr;
    uint32_t count = array_type->get_num_elements();
    for (uint32_t i = 0; i < count; ++i) {
      new_element_type = r_extract_resources(param, chain, descriptors, element_type, resource_index);
    }
    if (new_element_type != nullptr) {
      return ShaderType::register_type(ShaderType::Array(new_element_type, count));
    } else {
      return nullptr;
    }
  }
  if (const ShaderType::Struct *struct_type = type->as_struct()) {
    ShaderType::Struct new_struct;
    for (uint32_t i = 0; i < struct_type->get_num_members(); ++i) {
      const ShaderType::Struct::Member &member = struct_type->get_member(i);

      AccessChain member_chain(chain);
      member_chain.append(i);
      const ShaderType *new_member_type = r_extract_resources(param, member_chain, descriptors, member.type, resource_index);
      if (new_member_type != nullptr) {
        new_struct.add_member(new_member_type, member.name, member.offset);
      }
    }
    if (new_struct.get_num_members() > 0) {
      return ShaderType::register_type(std::move(new_struct));
    } else {
      return nullptr;
    }
  }
  if (type->as_resource() == nullptr) {
    return type;
  }

  Descriptor &desc = descriptors[chain];
  desc._resource_ids.push_back(param._binding->get_resource_id(resource_index++));

  if (desc._binding == nullptr) {
    desc._binding = param._binding;
    desc._stage_mask = param._stage_mask;
    desc._pipeline_stage_mask = 0;

    if (desc._stage_mask & VK_SHADER_STAGE_VERTEX_BIT) {
      desc._pipeline_stage_mask |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    }
    if (desc._stage_mask & VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT) {
      desc._pipeline_stage_mask |= VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT;
    }
    if (desc._stage_mask & VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT) {
      desc._pipeline_stage_mask |= VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT;
    }
    if (desc._stage_mask & VK_SHADER_STAGE_GEOMETRY_BIT) {
      desc._pipeline_stage_mask |= VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT;
    }
    if (desc._stage_mask & VK_SHADER_STAGE_FRAGMENT_BIT) {
      desc._pipeline_stage_mask |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    }
    if (desc._stage_mask & VK_SHADER_STAGE_COMPUTE_BIT) {
      desc._pipeline_stage_mask |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    }

    if (const ShaderType::SampledImage *sampler = type->as_sampled_image()) {
      desc._type =
        (sampler->get_texture_type() == Texture::TT_buffer_texture)
          ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER
          : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      desc._access = ShaderType::Access::READ_ONLY;
    }
    else if (const ShaderType::Image *image = type->as_image()) {
      desc._type =
        (image->get_texture_type() == Texture::TT_buffer_texture)
          ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
          : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      desc._access = image->get_access();
    }
    else if (const ShaderType::StorageBuffer *buffer = type->as_storage_buffer()) {
      desc._type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      desc._access = buffer->get_access();
    }
  }

  return nullptr;
}

/**
 * Creates a descriptor set to hold the TextureAttrib textures in this shader.
 * Result is returned and also stored in _tattr_descriptor_set_layout.
 */
VkDescriptorSetLayout VulkanShaderContext::
make_texture_attrib_descriptor_set_layout(VkDevice device) {
  size_t num_descriptors = _tattr_descriptors.size();
  VkDescriptorSetLayoutBinding *bindings;
  bindings = (VkDescriptorSetLayoutBinding *)alloca(sizeof(VkDescriptorSetLayoutBinding) * num_descriptors);

  size_t i = 0;
  for (const Descriptor &desc : _tattr_descriptors) {
    VkDescriptorSetLayoutBinding &binding = bindings[i];
    binding.binding = i++;
    binding.descriptorType = desc._type;
    binding.descriptorCount = desc._resource_ids.size();
    binding.stageFlags = desc._stage_mask;
    binding.pImmutableSamplers = nullptr;
  }

  VkDescriptorSetLayoutCreateInfo set_info;
  set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  set_info.pNext = nullptr;
  set_info.flags = 0;
  set_info.bindingCount = i;
  set_info.pBindings = bindings;

  VkDescriptorSetLayout result;
  VkResult
  err = vkCreateDescriptorSetLayout(device, &set_info, nullptr, &result);
  if (err) {
    vulkan_error(err, "Failed to create descriptor set layout for TextureAttrib");
    return VK_NULL_HANDLE;
  }

  _tattr_descriptor_set_layout = result;
  return result;
}

/**
 * Creates a descriptor set to hold the shader inputs in this shader.
 * Result is returned and also stored in _sattr_descriptor_set_layout.
 */
VkDescriptorSetLayout VulkanShaderContext::
make_shader_attrib_descriptor_set_layout(VkDevice device) {
  size_t num_descriptors = _sattr_descriptors.size() + 1;
  VkDescriptorSetLayoutBinding *bindings;
  bindings = (VkDescriptorSetLayoutBinding *)alloca(sizeof(VkDescriptorSetLayoutBinding) * num_descriptors);

  size_t i = 0;

  // First binding is for the UBO.
  if (_shader_input_block._size > 0) {
    VkDescriptorSetLayoutBinding &binding = bindings[i];
    binding.binding = i++;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    binding.descriptorCount = 1;
    binding.stageFlags = _shader_input_block._stage_mask;
    binding.pImmutableSamplers = nullptr;
  }

  // Then the descriptors.
  for (const Descriptor &desc : _sattr_descriptors) {
    VkDescriptorSetLayoutBinding &binding = bindings[i];
    binding.binding = i++;
    binding.descriptorType = desc._type;
    binding.descriptorCount = desc._resource_ids.size();
    binding.stageFlags = desc._stage_mask;
    binding.pImmutableSamplers = nullptr;
  }

  VkDescriptorSetLayoutCreateInfo set_info;
  set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  set_info.pNext = nullptr;
  set_info.flags = 0;
  set_info.bindingCount = i;
  set_info.pBindings = bindings;

  VkDescriptorSetLayout result;
  VkResult
  err = vkCreateDescriptorSetLayout(device, &set_info, nullptr, &result);
  if (err) {
    vulkan_error(err, "Failed to create descriptor set layout for ShaderAttrib");
    return VK_NULL_HANDLE;
  }

  _sattr_descriptor_set_layout = result;
  return result;
}

/**
 * Creates a descriptor set to hold the dynamic uniform blocks in this shader.
 */
VkDescriptorSetLayout VulkanShaderContext::
make_dynamic_uniform_descriptor_set_layout(VkDevice device) {
  VkDescriptorSetLayoutBinding bindings[2];

  // This is a dynamic UBO, which means that we'll be specifying the offsets in
  // the bind call, rather than when writing the descriptor set.
  size_t count = 0;
  if (_other_state_block._size > 0) {
    VkDescriptorSetLayoutBinding &binding = bindings[count];
    binding.binding = count++;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    binding.descriptorCount = 1;
    binding.stageFlags = _other_state_block._stage_mask;
    binding.pImmutableSamplers = nullptr;
  }

  VkDescriptorSetLayoutCreateInfo set_info;
  set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  set_info.pNext = nullptr;
  set_info.flags = 0;
  set_info.bindingCount = count;
  set_info.pBindings = bindings;

  VkDescriptorSetLayout result;
  VkResult
  err = vkCreateDescriptorSetLayout(device, &set_info, nullptr, &result);
  if (err) {
    vulkan_error(err, "Failed to create descriptor set layout for dynamic uniforms");
    return VK_NULL_HANDLE;
  }

  _dynamic_uniform_descriptor_set_layout = result;
  return result;
}

/**
 *
 */
bool VulkanShaderContext::
fetch_descriptor(VulkanGraphicsStateGuardian *gsg, const Descriptor &desc,
                 VkWriteDescriptorSet &write,
                 VkDescriptorImageInfo *&image_infos,
                 VkDescriptorBufferInfo *&buffer_infos,
                 VkBufferView *&texel_buffer_views) {

  ShaderInputBinding::State state;
  state.gsg = gsg;
  state.matrix_cache = _matrix_cache.data();

  write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  write.pNext = nullptr;
  write.dstArrayElement = 0;
  write.descriptorCount = desc._resource_ids.size();
  write.descriptorType = desc._type;
  write.pImageInfo = nullptr;
  write.pBufferInfo = nullptr;
  write.pTexelBufferView = nullptr;

  PreparedGraphicsObjects *pgo = gsg->get_prepared_objects();

  switch (desc._type) {
  case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
    write.pImageInfo = image_infos;

    for (ResourceId id : desc._resource_ids) {
      SamplerState sampler;
      int view = gsg->get_current_tex_view_offset();
      PT(Texture) texture = desc._binding->fetch_texture(state, id, sampler, view);

      VulkanTextureContext *tc;
      tc = gsg->use_texture(texture,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            desc._pipeline_stage_mask,
                            VK_ACCESS_2_SHADER_READ_BIT);

      VulkanSamplerContext *sc;
      DCAST_INTO_R(sc, sampler.prepare_now(pgo, gsg), false);

      VkDescriptorImageInfo &image_info = *image_infos++;
      image_info.sampler = sc->_sampler;
      image_info.imageView = tc ? tc->get_image_view(view) : VK_NULL_HANDLE;
      image_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    break;

  case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
    write.pTexelBufferView = texel_buffer_views;

    for (ResourceId id : desc._resource_ids) {
      SamplerState sampler;
      int view = gsg->get_current_tex_view_offset();
      PT(Texture) texture = desc._binding->fetch_texture(state, id, sampler, view);

      VulkanTextureContext *tc;
      tc = gsg->use_texture(texture,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            desc._pipeline_stage_mask,
                            VK_ACCESS_2_SHADER_READ_BIT);

      VkBufferView &texel_buffer_view = *texel_buffer_views++;
      texel_buffer_view = tc ? tc->get_buffer_view(view) : VK_NULL_HANDLE;
    }
    break;

  case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
  case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
    if (desc._type == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) {
      write.pTexelBufferView = texel_buffer_views;
    } else {
      write.pImageInfo = image_infos;
    }

    for (ResourceId id : desc._resource_ids) {
      ShaderType::Access access = ShaderType::Access::READ_WRITE;
      int z = -1;
      int n = 0;
      PT(Texture) texture = desc._binding->fetch_texture_image(state, id, access, z, n);
      access = access & desc._access;

      VkAccessFlags2 access_mask = 0;
      if ((access & ShaderType::Access::READ_ONLY) != ShaderType::Access::NONE) {
        access_mask |= VK_ACCESS_2_SHADER_READ_BIT;
      }
      if ((access & ShaderType::Access::WRITE_ONLY) != ShaderType::Access::NONE) {
        access_mask |= VK_ACCESS_2_SHADER_WRITE_BIT;
      }

      VulkanTextureContext *tc;
      tc = gsg->use_texture(texture, VK_IMAGE_LAYOUT_GENERAL,
                            desc._pipeline_stage_mask, access_mask);

      int view = gsg->get_current_tex_view_offset();
      if (desc._type == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) {
        VkBufferView &texel_buffer_view = *texel_buffer_views++;
        texel_buffer_view = tc ? tc->get_buffer_view(view) : VK_NULL_HANDLE;
      } else {
        VkDescriptorImageInfo &image_info = *image_infos++;
        image_info.sampler = VK_NULL_HANDLE;
        image_info.imageView = tc ? tc->get_image_view(view) : VK_NULL_HANDLE;
        image_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      }
    }
    break;

  case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
    write.pBufferInfo = buffer_infos;

    for (ResourceId id : desc._resource_ids) {
      PT(ShaderBuffer) buffer = desc._binding->fetch_shader_buffer(state, id);

      VkAccessFlags2 access_mask = 0;
      if ((desc._access & ShaderType::Access::READ_ONLY) != ShaderType::Access::NONE) {
        access_mask |= VK_ACCESS_2_SHADER_READ_BIT;
      }
      if ((desc._access & ShaderType::Access::WRITE_ONLY) != ShaderType::Access::NONE) {
        access_mask |= VK_ACCESS_2_SHADER_WRITE_BIT;
      }

      VulkanBufferContext *bc;
      bc = gsg->use_shader_buffer(buffer, desc._pipeline_stage_mask, access_mask);

      VkDescriptorBufferInfo &buffer_info = *buffer_infos++;
      buffer_info.buffer = bc->_buffer;
      buffer_info.offset = 0;
      buffer_info.range = VK_WHOLE_SIZE;
    }
    break;

  default:
    nassertr(false, false);
    return false;
  }

  return true;
}

/**
 * Updates the descriptor set containing all the texture attributes.
 */
bool VulkanShaderContext::
update_tattr_descriptor_set(VulkanGraphicsStateGuardian *gsg, VkDescriptorSet ds) {
  PStatTimer timer(_update_tattr_descriptor_set_pcollector);

  VkWriteDescriptorSet *writes = (VkWriteDescriptorSet *)alloca(_tattr_descriptors.size() * sizeof(VkWriteDescriptorSet));
  VkDescriptorImageInfo *image_infos = (VkDescriptorImageInfo *)alloca(_num_tattr_descriptor_elements * sizeof(VkDescriptorImageInfo));
  VkDescriptorBufferInfo *buffer_infos = (VkDescriptorBufferInfo *)alloca(_num_tattr_descriptor_elements * sizeof(VkDescriptorBufferInfo));
  VkBufferView *texel_buffer_views = (VkBufferView *)alloca(_num_tattr_descriptor_elements * sizeof(VkBufferView));

  size_t wi = 0;
  size_t di = 0;
  for (const Descriptor &desc : _tattr_descriptors) {
    if (!fetch_descriptor(gsg, desc, writes[wi], image_infos, buffer_infos, texel_buffer_views)) {
      return false;
    }
    writes[wi].dstSet = ds;
    writes[wi].dstBinding = di++;
    ++wi;
  }
  gsg->_vkUpdateDescriptorSets(gsg->_device, wi, writes, 0, nullptr);
  return true;
}

/**
 * Updates the descriptor set containing all the ShaderAttrib textures.
 */
bool VulkanShaderContext::
update_sattr_descriptor_set(VulkanGraphicsStateGuardian *gsg, VkDescriptorSet ds) {
  PStatTimer timer(_update_sattr_descriptor_set_pcollector);

  // Allocate enough memory.
  size_t max_num_descriptors = 1 + _sattr_descriptors.size();
  VkWriteDescriptorSet *writes = (VkWriteDescriptorSet *)alloca(max_num_descriptors * sizeof(VkWriteDescriptorSet));
  VkDescriptorImageInfo *image_infos = (VkDescriptorImageInfo *)alloca(_num_sattr_descriptor_elements * sizeof(VkDescriptorImageInfo));
  VkDescriptorBufferInfo *buffer_infos = (VkDescriptorBufferInfo *)alloca(_num_sattr_descriptor_elements * sizeof(VkDescriptorBufferInfo));
  VkBufferView *texel_buffer_views = (VkBufferView *)alloca(_num_sattr_descriptor_elements * sizeof(VkBufferView));

  // First the UBO, then the shader input textures.
  size_t di = 0;
  size_t wi = 0;

  VkDescriptorBufferInfo buffer_info;
  if (_shader_input_block._size > 0) {
    buffer_info.offset = update_sattr_uniforms(gsg, buffer_info.buffer);
    buffer_info.range = _shader_input_block._size;

    VkWriteDescriptorSet &write = writes[wi++];
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.pNext = nullptr;
    write.dstSet = ds;
    write.dstBinding = di;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    write.pImageInfo = nullptr;
    write.pBufferInfo = &buffer_info;
    write.pTexelBufferView = nullptr;

    ++di;
  }

  for (const Descriptor &desc : _sattr_descriptors) {
    if (!fetch_descriptor(gsg, desc, writes[wi], image_infos, buffer_infos, texel_buffer_views)) {
      return false;
    }
    writes[wi].dstSet = ds;
    writes[wi].dstBinding = di++;
    ++wi;
  }
  gsg->_vkUpdateDescriptorSets(gsg->_device, wi, writes, 0, nullptr);
  return true;
}

/**
 * Updates the ShaderPtrSpec uniforms, which change with the ShaderAttrib.
 */
uint32_t VulkanShaderContext::
update_sattr_uniforms(VulkanGraphicsStateGuardian *gsg, VkBuffer &buffer) {
  if (_shader_input_block._size == 0) {
    return 0;
  }

  uint32_t ubo_offset;
  void *ptr = gsg->alloc_dynamic_uniform_buffer(_shader_input_block._size, buffer, ubo_offset);

  ShaderInputBinding::State state;
  state.gsg = gsg;
  state.matrix_cache = _matrix_cache.data();

  for (const Block::Binding &binding : _shader_input_block._bindings) {
    binding._binding->fetch_data(state, (unsigned char *)ptr + binding._offset);
  }

  return ubo_offset;
}

/**
 * Updates the ShaderMatSpec uniforms, if they have changed.
 */
uint32_t VulkanShaderContext::
update_dynamic_uniforms(VulkanGraphicsStateGuardian *gsg, int altered) {
  if (_other_state_block._size == 0) {
    return 0;
  }

  if (altered & _other_state_block._deps) {
    if (altered & _matrix_cache_deps) {
      gsg->update_shader_matrix_cache(_shader, _matrix_cache.data(), altered);
    }

    VkBuffer ubo;
    void *ptr = gsg->alloc_dynamic_uniform_buffer(_other_state_block._size, ubo, _dynamic_uniform_offset);

    ShaderInputBinding::State state;
    state.gsg = gsg;
    state.matrix_cache = _matrix_cache.data();

    for (const Block::Binding &binding : _other_state_block._bindings) {
      binding._binding->fetch_data(state, (unsigned char *)ptr + binding._offset);
    }

    if (ubo != _uniform_buffer) {
      // If the buffer has changed, we need to recreate this descriptor set.
      gsg->update_dynamic_uniform_descriptor_set(this);
      _uniform_buffer = ubo;
    }
  }

  return _dynamic_uniform_offset;
}

/**
 * Removes all items from the pipeline cache.
 */
void VulkanShaderContext::
clear_pipeline_cache() {
  for (auto &item : _pipeline_map) {
    const PipelineKey &key = item.first;

    unref_delete(key._format);
    if (key._render_mode_attrib != nullptr) {
      unref_delete(key._render_mode_attrib);
    }
    if (key._color_blend_attrib != nullptr) {
      unref_delete(key._color_blend_attrib);
    }
    if (key._alpha_test_attrib != nullptr) {
      unref_delete(key._alpha_test_attrib);
    }
    if (key._depth_bias_attrib != nullptr) {
      unref_delete(key._depth_bias_attrib);
    }
  }

  _pipeline_map.clear();

  // Invalidate the inline cache as well.
  for (size_t i = 0; i < pipeline_cache_size; ++i) {
    _pipeline_cache[i]._pipeline = VK_NULL_HANDLE;
  }
}

/**
 * Returns a VkPipeline for the given RenderState+GeomVertexFormat combination.
 */
VkPipeline VulkanShaderContext::
get_pipeline(VulkanGraphicsStateGuardian *gsg, const RenderState *state,
             const GeomVertexFormat *format, VkPrimitiveTopology topology,
             uint32_t patch_control_points, uint32_t fb_config, bool instanced) {
  PipelineKey key;
  key._packed_state = (uint32_t)topology << PipelineKey::PS_topology_shift;
  key._format = format;
  key._fb_config = fb_config;

  if (topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) {
    key._packed_state |= (patch_control_points - 1) << PipelineKey::PS_patch_control_points_shift;
  }

  const ColorAttrib *color_attr;
  state->get_attrib_def(color_attr);
  key._packed_state |= (uint32_t)color_attr->get_color_type() << PipelineKey::PS_color_type_shift;

  const RenderModeAttrib *render_mode;
  if (state->get_attrib(render_mode) &&
      (render_mode->get_mode() == RenderModeAttrib::M_wireframe ||
       render_mode->get_mode() == RenderModeAttrib::M_point)) {
    key._render_mode_attrib = render_mode;
  }

  const CullFaceAttrib *cull_face;
  state->get_attrib_def(cull_face);
  key._packed_state |= (uint32_t)cull_face->get_effective_mode() << PipelineKey::PS_cull_face_mode_shift;

  const DepthWriteAttrib *depth_write;
  state->get_attrib_def(depth_write);
  key._packed_state |= (uint32_t)depth_write->get_mode() << PipelineKey::PS_depth_write_shift;

  const DepthTestAttrib *depth_test;
  state->get_attrib_def(depth_test);
  key._depth_test_mode = depth_test->get_mode();

  const ColorWriteAttrib *color_write;
  state->get_attrib_def(color_write);
  key._packed_state |= (uint32_t)color_write->get_channels() << PipelineKey::PS_color_write_channels_shift;

  const LogicOpAttrib *logic_op;
  state->get_attrib_def(logic_op);
  key._packed_state |= (uint32_t)logic_op->get_operation() << PipelineKey::PS_logic_op_shift;

  const ColorBlendAttrib *color_blend;
  if (state->get_attrib(color_blend) && color_blend->get_mode() != ColorBlendAttrib::M_none) {
    key._color_blend_attrib = color_blend;
  } else {
    const TransparencyAttrib *transp;
    state->get_attrib_def(transp);
    key._packed_state |= (uint32_t)transp->get_mode() << PipelineKey::PS_transparency_mode_shift;
  }

  if (state->get_alpha_test_mode() != RenderAttrib::M_none &&
      state->get_alpha_test_mode() != RenderAttrib::M_always) {
    const AlphaTestAttrib *alpha_test;
    state->get_attrib_def(alpha_test);
    key._alpha_test_attrib = alpha_test;
  }

  state->get_attrib(key._depth_bias_attrib);

  const DepthOffsetAttrib *depth_offset;
  CPT(DepthBiasAttrib) temp_depth_bias;
  if (state->get_attrib(depth_offset)) {
    int offset = depth_offset->get_offset();
    if (offset != 0) {
      if (key._depth_bias_attrib != nullptr) {
        temp_depth_bias = DCAST(DepthBiasAttrib, DepthBiasAttrib::make(
          key._depth_bias_attrib->get_slope_factor() - offset,
          key._depth_bias_attrib->get_constant_factor() - offset,
          key._depth_bias_attrib->get_clamp()));
      } else {
        temp_depth_bias =
          DCAST(DepthBiasAttrib, DepthBiasAttrib::make(-offset, -offset));
      }
      key._depth_bias_attrib = temp_depth_bias;
    }
  }

  if (instanced) {
    key._packed_state |= PipelineKey::PS_instanced_mask;
  }

  // Check the small inline cache first.
  for (size_t i = 0; i < pipeline_cache_size; ++i) {
    if (_pipeline_cache[i]._pipeline != VK_NULL_HANDLE && _pipeline_cache[i]._key == key) {
      gsg->_pipeline_cache_inline_hits_pcollector.add_level(1);
      return _pipeline_cache[i]._pipeline;
    }
  }

  // Fall back to the full map.
  VkPipeline pipeline;
  if (auto it = _pipeline_map.find(key); it == _pipeline_map.end()) {
    pipeline = gsg->make_pipeline(this, key);
    _pipeline_map[key] = pipeline;

    // Increment reference counts.
    key._format->ref();
    if (key._render_mode_attrib != nullptr) {
      key._render_mode_attrib->ref();
    }
    if (key._color_blend_attrib != nullptr) {
      key._color_blend_attrib->ref();
    }
    if (key._alpha_test_attrib != nullptr) {
      key._alpha_test_attrib->ref();
    }
    if (key._depth_bias_attrib != nullptr) {
      key._depth_bias_attrib->ref();
    }
  } else {
    gsg->_pipeline_cache_main_hits_pcollector.add_level(1);
    pipeline = it->second;
  }

  // Insert into inline cache, evicting oldest.  We don't need to increment the
  // reference counts here since if it's in here, it's also guaranteed to be in
  // the main map.
  auto &slot = _pipeline_cache[_pipeline_cache_next];
  slot._key = std::move(key);
  slot._pipeline = pipeline;
  _pipeline_cache_next = (_pipeline_cache_next + 1) % pipeline_cache_size;

  return pipeline;
}

/**
 * Returns a VkPipeline for running a compute shader.
 */
VkPipeline VulkanShaderContext::
get_compute_pipeline(VulkanGraphicsStateGuardian *gsg) {
  if (_compute_pipeline != VK_NULL_HANDLE) {
    return _compute_pipeline;
  }

  nassertr(_bind_point == VK_PIPELINE_BIND_POINT_COMPUTE, VK_NULL_HANDLE);

  VkPipeline pipeline = gsg->make_compute_pipeline(this);
  _compute_pipeline = pipeline;
  return pipeline;
}
