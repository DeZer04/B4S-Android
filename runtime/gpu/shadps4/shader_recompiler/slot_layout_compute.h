// B4S (LIFT, 2026-12-03): the API-slot layout of a translated stage (slot_layout.h, slot_layout.cpp).
#pragma once

#include "shader_recompiler/slot_layout.h"

namespace Serialization {
struct Archive;
}

namespace Shader {

struct Info;
struct RuntimeInfo;

/// Fills info.slot_bindings (the binding table) when runtime_info.slot_layout is on, and records the
/// layout's iro_hash in info.slot_iro_hash. False when the stage does not fit (too many unnamed
/// descriptors or push data, two resources in one binding): the table is cleared and
/// info.slot_layout_failed is set; the SPIR-V then has the sequential layout (SlotMode false), and the
/// draw has to go the PM4 way (a runtime info without slot_layout) instead.
bool ComputeSlotBindings(Info& info, const RuntimeInfo& runtime_info);

/// Whether a stage's SPIR-V for runtime_info has the slot layout and info's table describes it: the
/// layout is on, info's table was made for this IRO, and the stage fits. Binding code checks this.
bool SlotMode(const Info& info, const RuntimeInfo& runtime_info);

/// SlotState of a specialization made from info for runtime_info (Unknown: info's table is for
/// another IRO or none).
SlotState GetSlotState(const Info& info, const RuntimeInfo& runtime_info);

/// The optional trailing block of a cache .meta in the slot layout (RegisterShaderMeta, LoadShaderMeta;
/// the meta version then has SlotMetaFlag): "SLT1", runtime_info.slot_layout, info's slot_iro_hash,
/// failure flag and binding table.
constexpr u32 SlotMetaMagic = 0x31544c53u;
void SerializeSlotState(Serialization::Archive& ar, const Info& info, const RuntimeInfo& runtime_info);
/// False (and nothing changed) when the block is not there or damaged.
bool DeserializeSlotState(Serialization::Archive& ar, Info& info, RuntimeInfo& runtime_info);

/// The slot binding of buffer / image / sampler `resource` (kind: StorageBuffer for buffers, SampledImage
/// for images, Sampler for samplers), or null.
const SlotBinding* FindSlotBinding(const Info& info, SlotDescriptor kind, u32 resource);

/// Copies the slot-layout state of a freshly translated permutation (binding table, SRT origins, failure,
/// IRO hash) into the program's Info, which the pipeline cache hands to the binding code.
void AdoptSlotState(Info& program_info, const Info& translated);

} // namespace Shader
