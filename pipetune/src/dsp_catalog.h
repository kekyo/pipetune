/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#ifndef PIPETUNE_DSP_CATALOG_H
#define PIPETUNE_DSP_CATALOG_H

#include <yyjson.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pipetune {

enum class ParameterKind {
  floating,
  integer,
  boolean,
  enumeration
};

struct ParameterElement {
  std::string_view directKey;
  std::string_view arrayKey;
  std::string_view objectArrayKey;
  std::string_view memberKey;
  std::size_t containerIndex;
  ParameterKind kind;
  double minimum;
  double maximum;
  double defaultValue;
  std::span<const std::string_view> enumerationValues;
  bool rejectInvalid;
};

struct StructuredParameter {
  bool present;
  std::string_view key;
  std::string_view defaultValue;
  std::uint32_t maxItems;
};

struct DspDefinition {
  std::string_view displayName;
  std::string_view typeName;
  std::uint32_t hash;
  std::uint32_t floatCount;
  std::span<const ParameterElement> elements;
  StructuredParameter structured;
  std::uint32_t paramBytesCapacity;
  std::array<std::uint32_t, 32> assetCapacities;
  bool requiresExternalAssets;
  // Observation-only kernels are registered but never instantiated by presets.
  bool visualizationOnly;
};

struct PackedParameters {
  const DspDefinition *definition;
  std::vector<float> floats;
  std::vector<std::uint8_t> bytes;
  std::string error;
};

/**
 * @param name EffeTune display name from a remote pipeline.
 * @return True if a remote preset can contain this effect, including visualization-only stages.
 */
bool acceptsRemoteEffect(std::string_view name);
/**
 * Identifies stages that can stay bypassed during an edit to another stage.
 * @param name Display name from the local preset.
 * @return True when no missing external data needs to be checked again.
 */
bool canRetainBypassedEffect(std::string_view name);
/** Returns editable stages in short format, omitting local host state and its stage indices. */
std::string remotePipeline(std::string_view recipe);
/**
 * Restores local hosted plug-ins at their original positions after a remote edit.
 * @param recipe Complete local preset before the edit.
 * @param edited Validated short-form pipeline from the remote editor.
 * @return A playback recipe retaining the original plug-in state.
 */
std::string restoreHostedPlugins(std::string_view recipe, std::string edited);
std::span<const DspDefinition> generatedDspCatalog();
const DspDefinition *findDspByDisplayName(std::string_view displayName);
const DspDefinition *findDspByTypeName(std::string_view typeName);
/** Rejects remote numeric values that would otherwise be silently clamped or defaulted. */
std::string validateRemoteParameters(const DspDefinition &definition, yyjson_val *parameters);
PackedParameters packDspParameters(const DspDefinition &definition, yyjson_val *parameters);

} // namespace pipetune

#endif
