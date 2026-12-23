/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include "pipetune/dsp_pipeline.h"

#include "dsp_backend_loader.h"
#include "dsp_pipeline_edit.h"
#include "audio_bridge.h"
#include "bass_management_config.h"
#include "dsp_catalog.h"
#include "generated_fir_asset.h"
#include "ir_asset_loader.h"
#include "sfz_asset_loader.h"
#include "room_asset_loader.h"
#include "speaker_correction_asset.h"
#include "asset_file.h"
#include "preparation_dispatcher.h"
#include "measurement_store.h"
#include <cstdlib>

#include <yyjson.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace pipetune {

constexpr auto kMaximumPresetBytes = std::uintmax_t{8u * 1024u * 1024u};
constexpr auto kMaximumInstances = std::size_t{96};
constexpr auto kPipelineDescriptorVersion = std::uint32_t{1};
constexpr auto kPipelineDescriptorHeaderBytes = std::size_t{8};
constexpr auto kPipelineDescriptorNodeBytes = std::size_t{12};

struct SfzEventInstance {
  et_instance instance;
  std::uint32_t channels;
  std::uint32_t hash;
  std::vector<float> parameters;
  std::size_t previewIndex;
};

// Event detection suppresses note starts in its first analysis frame. Seed that
// frame with silence so the first input after preparation or reset is admitted.
static et_status primeSfzEvent(const pipetune_live_api &api, pipetune_engine *engine,
    SfzEventInstance &sfz, float sampleRate, std::uint32_t maxFrames) noexcept {
  auto *silence = api.arenaCombinedPtr(engine);
  if (silence == nullptr) return ET_ERR_STATE;
  const auto preview = sfz.parameters[sfz.previewIndex];
  if (preview >= 0.0F) {
    // Keep preview playback at its first sample while priming only the analysis.
    sfz.parameters[sfz.previewIndex] = -1.0F;
    const auto status = api.instanceSetParams(engine, sfz.instance,
        sfz.parameters.data(), static_cast<std::uint32_t>(sfz.parameters.size()), sfz.hash, 0u);
    sfz.parameters[sfz.previewIndex] = preview;
    if (status != ET_OK) return status;
  }
  // Match SFZ's 20 ms analysis hop, including the upstream frame bounds.
  const auto hop = std::clamp(static_cast<std::uint32_t>(std::lround(sampleRate * 0.02)), 16u, 8192u);
  auto status = et_status{ET_OK};
  for (auto offset = 0u; offset < hop; ) {
    const auto frames = std::min(maxFrames, hop - offset);
    std::fill_n(silence, sfz.channels * frames, 0.0F);
    status = api.instanceProcess(engine, sfz.instance, silence, sfz.channels,
        frames, offset / static_cast<double>(sampleRate));
    if (status != ET_OK) break;
    offset += frames;
  }
  if (preview >= 0.0F) {
    const auto restored = api.instanceSetParams(engine, sfz.instance,
        sfz.parameters.data(), static_cast<std::uint32_t>(sfz.parameters.size()), sfz.hash, 0u);
    if (status == ET_OK) status = restored;
  }
  return status;
}

// Each snapshot contains the latest change to every edited instance. The control
// thread owns one buffer, the processing thread owns one, and an atomic index
// exchanges the third. Only the control thread copies or destroys vectors.
struct LiveParameters {
  std::size_t index;
  et_instance instance;
  std::uint32_t hash;
  std::vector<float> values;
  std::uint64_t revision;
};

struct ActiveNode {
  et_instance instance;
  std::uint8_t inputBus;
  std::uint8_t outputBus;
  std::int8_t channelSpec;
  bool enabled = true;
};

struct LatencyEdit {
  et_instance instance;
  std::uint32_t hash;
  std::vector<float> before;
  std::vector<float> after;
  bool resume;
};

// These records are control-side only. Keep each reservation and cache pin
// with the instance whose native storage it protects, even after reordering.
struct InstanceRecord {
  ActiveNode route{};
  bool replaceable = false;
  std::size_t parameterIndex = 0;
  std::vector<float> parameters;
  pipetune_effetune_asset_info_v1 info{};
  std::vector<AssetFileSnapshot> snapshots;
  std::vector<std::filesystem::path> files;
  std::shared_ptr<const AssetCachePin> pin;
  AssetMemoryReservation memory;
};

struct DspPipeline::Impl {
  std::vector<std::uint64_t> appliedEdits;
  std::vector<LiveParameters> acceptedEdits;
  std::array<std::vector<LiveParameters>, 3> buffers;
  static constexpr unsigned dirty = 4;
  static_assert(std::atomic<unsigned>::is_always_lock_free);
  std::atomic<unsigned> mailbox{1};
  unsigned writer = 2, reader = 0;
  std::uint64_t editRevision = 0;
  std::shared_ptr<const DspBackend> backend;
  pipetune_engine *engine = nullptr;
  bool bypass = false;
  float sampleRate = 0.0F;
  std::uint32_t maxChannels = 0;
  std::uint32_t outputChannelCount = 0;
  std::uint32_t maxFrames = 0;
  std::atomic<std::uint32_t> latencyFrames{0};
  AudioTransitionSilencer transition{0};
  bool rendered = false;

  std::uint32_t fadeFrames() const noexcept { return static_cast<std::uint32_t>(sampleRate * 0.005F); }
  bool publishRoute(DspOwner owner, std::span<const std::uint8_t> descriptor,
                    cardio::cancellation cancellation, const LatencyEdit *edit = nullptr);
  std::atomic<std::size_t> activePluginCount{0};
  std::vector<PresetEntry> presetEntries;
  std::shared_ptr<const std::string> presetRecipe;
  PipelineLoadContext loadContext;
  std::vector<std::filesystem::path> dependencyFiles;
  bool inferChannels = false;
  std::vector<InstanceRecord> records;
  std::vector<SfzEventInstance> sfzEventInstances;

  ~Impl() {
    if (engine != nullptr && backend != nullptr) {
      dspBackendApi(*backend).live->engineDestroy(engine);
    }
  }
};

struct DspPipelineEdit::Data {
  std::uint64_t sequence;
  std::shared_ptr<const std::string> original;
  std::shared_ptr<const DspBackend> backend;
  PipelineBuildOptions options;
  PipelineLoadContext context;
  std::vector<std::vector<AssetFileSnapshot>> snapshots;
  std::vector<bool> replaceable;
  std::uint32_t outputs;
  std::vector<ActiveNode> routes;
  std::vector<std::size_t> order;
  std::shared_ptr<const std::string> proposed;
  bool matchRoutes(yyjson_val *before, yyjson_val *after);
  bool prepareLatencyEdit(yyjson_val *before, yyjson_val *after);
  std::optional<LatencyEdit> timing;
  std::size_t index = SIZE_MAX;
  std::unique_ptr<DspPipeline::Impl> candidate;
  AssetMemoryReservation working;
  PreparedDspAsset owned;
  std::shared_ptr<const SharedPreparedAsset> shared;
};

DspPipelineEdit::DspPipelineEdit(const DspPipelineSlot &slot) {
  const auto &source = *slot.current_->implementation_;
  if (slot.stagedPrevious_ || !source.engine || !source.presetRecipe) return;
  // An omitted processor may become usable when a missing measurement
  // appears. Only the full loader can create the missing instance. Hosted
  // plug-ins and rate/channel restrictions do not depend on external data.
  for (const auto &entry : source.presetEntries)
    if (entry.state == PresetEntryState::ignored && !entry.diagnostics.empty() &&
        !canRetainBypassedEffect(entry.name)) return;
  data_ = std::make_unique<Data>();
  data_->sequence = slot.activationSequence_.load();
  data_->original = source.presetRecipe;
  data_->backend = source.backend;
  data_->context = source.loadContext;
  data_->outputs = source.outputChannelCount;
  data_->options = {source.sampleRate, source.maxChannels, source.maxFrames, source.inferChannels};
  for (const auto &record : source.records) {
    data_->routes.push_back(record.route);
    data_->snapshots.push_back(record.snapshots);
    data_->replaceable.push_back(record.replaceable);
  }
}

DspPipelineEdit::~DspPipelineEdit() = default;

PipelineLoadContext defaultPipelineLoadContext(std::uint32_t sfzMaxSizeMiB) {
  if (!sfzMaxSizeMiBIsValid(sfzMaxSizeMiB)) throw std::invalid_argument("SFZ budget is invalid");
  const auto *xdg = std::getenv("XDG_CONFIG_HOME");
  const auto *home = std::getenv("HOME");
  const auto directory = resolveEffeTuneDirectory(xdg == nullptr ? "" : xdg, home == nullptr ? "" : home);
  const auto *xdgCache = std::getenv("XDG_CACHE_HOME");
  auto cache = xdgCache != nullptr && *xdgCache != '\0' && std::filesystem::path(xdgCache).is_absolute() ?
      std::filesystem::path(xdgCache) : home != nullptr && *home != '\0' ? std::filesystem::path(home) / ".cache" : std::filesystem::path{};
  if (!cache.empty()) cache /= "pipetune";
  return {.measurementDirectory = directory.empty() ? std::filesystem::path{} : directory / "measurement-backups",
          .effetuneDirectory = directory, .assetCache = {.directory = std::move(cache)},
          .sfzMaximumBytes = std::uint64_t{sfzMaxSizeMiB} * 1024 * 1024};
}

std::span<const std::filesystem::path> DspPipeline::dependencyFiles() const noexcept {
  return implementation_->dependencyFiles;
}

std::span<const PresetEntry> DspPipeline::presetEntries() const noexcept {
  return implementation_->presetEntries;
}

struct PresetNode {
  std::string_view name;
  bool enabled;
  yyjson_val *parameters;
  yyjson_val *inputBus;
  yyjson_val *outputBus;
  yyjson_val *channel;
};

struct JsonDocumentDeleter {
  void operator()(yyjson_doc *document) const {
    yyjson_doc_free(document);
  }
};

using JsonDocument = std::unique_ptr<yyjson_doc, JsonDocumentDeleter>;

static PipelineLoadResult loadError(std::string message,
                                    std::vector<PipelineWarning> warnings = {},
                                    std::vector<std::filesystem::path> files = {}) {
  return {.pipeline = nullptr, .warnings = std::move(warnings),
          .dependencyFiles = std::move(files), .error = std::move(message)};
}

static std::string validateBuildOptions(const PipelineBuildOptions &options) {
  if (!std::isfinite(options.sampleRate) || options.sampleRate < 32000.0F ||
      options.sampleRate > 384000.0F) {
    return "sample rate must be between 32000 and 384000 Hz";
  }
  if (options.maxChannels == 0 || options.maxChannels > 16) {
    return "maximum channel count must be between one and sixteen";
  }
  if (options.maxFrames < 32) {
    return "maximum frame count must be at least 32";
  }
  return {};
}

static std::string nodeError(std::size_t index, std::string_view message) {
  return "preset node " + std::to_string(index) + ": " + std::string(message);
}

static yyjson_val *objectMember(yyjson_val *object, std::string_view key) {
  if (!yyjson_is_obj(object)) {
    return nullptr;
  }
  return yyjson_obj_getn(object, key.data(), key.size());
}

static bool parseEnabled(yyjson_val *value, bool defaultValue, bool &output) {
  if (value == nullptr) {
    output = defaultValue;
    return true;
  }
  if (yyjson_is_bool(value)) {
    output = yyjson_get_bool(value);
    return true;
  }
  if (yyjson_is_num(value)) {
    const auto number = yyjson_get_num(value);
    if (number == 0.0 || number == 1.0) {
      output = number == 1.0;
      return true;
    }
  }
  return false;
}

static bool normalizeNode(yyjson_val *value, std::size_t index, PresetNode &node,
                          std::string &error) {
  if (!yyjson_is_obj(value)) {
    error = nodeError(index, "must be an object");
    return false;
  }
  auto *longName = objectMember(value, "name");
  auto *shortName = objectMember(value, "nm");
  const auto isLong = longName != nullptr;
  auto *name = isLong ? longName : shortName;
  if (!yyjson_is_str(name)) {
    error = nodeError(index, "must have a string name");
    return false;
  }
  node.name = std::string_view(yyjson_get_str(name), yyjson_get_len(name));

  auto *enabled = objectMember(value, isLong ? "enabled" : "en");
  if (!parseEnabled(enabled, true, node.enabled)) {
    error = nodeError(index, "enabled must be boolean or 0/1");
    return false;
  }

  if (isLong) {
    node.parameters = objectMember(value, "parameters");
    if (node.parameters != nullptr && !yyjson_is_obj(node.parameters)) {
      error = nodeError(index, "parameters must be an object");
      return false;
    }
    node.inputBus = objectMember(value, "inputBus");
    node.outputBus = objectMember(value, "outputBus");
    node.channel = objectMember(value, "channel");
    if (node.parameters != nullptr) {
      if (node.inputBus == nullptr) {
        node.inputBus = objectMember(node.parameters, "ib");
      }
      if (node.outputBus == nullptr) {
        node.outputBus = objectMember(node.parameters, "ob");
      }
      if (node.channel == nullptr) {
        node.channel = objectMember(node.parameters, "ch");
      }
    }
  } else {
    node.parameters = value;
    node.inputBus = objectMember(value, "ib");
    node.outputBus = objectMember(value, "ob");
    node.channel = objectMember(value, "ch");
  }
  return true;
}

static bool parseBus(yyjson_val *value, std::uint8_t &output) {
  if (value == nullptr) {
    output = 0;
    return true;
  }
  if (!yyjson_is_int(value)) {
    return false;
  }
  const auto number = yyjson_get_num(value);
  if (number < 0.0 || number > 4.0) {
    return false;
  }
  output = static_cast<std::uint8_t>(number);
  return true;
}

static bool parseChannel(yyjson_val *value, std::int8_t &output) {
  if (value == nullptr || yyjson_is_null(value)) {
    output = -1;
    return true;
  }
  if (!yyjson_is_str(value)) {
    return false;
  }
  const auto channel = std::string_view(yyjson_get_str(value), yyjson_get_len(value));
  if (channel.empty()) {
    output = -1;
    return true;
  }
  if (channel == "A" || channel == "All") {
    output = -2;
    return true;
  }
  if (channel == "L" || channel == "Left" || channel == "1") {
    output = 0;
    return true;
  }
  if (channel == "R" || channel == "Right" || channel == "2") {
    output = 1;
    return true;
  }
  auto channelNumber = std::uint32_t{0};
  const auto parsed = std::from_chars(
      channel.data(), channel.data() + channel.size(), channelNumber);
  if (parsed.ec == std::errc{} &&
      parsed.ptr == channel.data() + channel.size() &&
      channelNumber >= 3u && channelNumber <= 16u) {
    output = static_cast<std::int8_t>(channelNumber - 1u);
    return true;
  }
  static constexpr auto channelPairs = std::array<std::string_view, 7>{
      "34", "56", "78", "910", "1112", "1314", "1516"};
  const auto pair = std::ranges::find(channelPairs, channel);
  if (pair != channelPairs.end()) {
    output = static_cast<std::int8_t>(
        17u + static_cast<std::uint32_t>(
                  std::distance(channelPairs.begin(), pair)));
    return true;
  }
  return false;
}

static std::uint32_t firstSelectedChannel(std::int8_t channelSpec) {
  if (channelSpec >= 16) return static_cast<std::uint32_t>(channelSpec - 16) * 2u;
  return channelSpec >= 0 ? static_cast<std::uint32_t>(channelSpec) : 0u;
}

static std::uint32_t selectedProcessingChannels(std::int8_t channelSpec,
                                                std::uint32_t maxChannels) {
  if (channelSpec == -2) {
    return maxChannels;
  }
  if (channelSpec == -1 || channelSpec >= 16) {
    return std::min(maxChannels, 2u);
  }
  return 1u;
}

struct PresetChannelLayout {
  std::uint32_t processingChannels = 2;
  std::uint32_t outputChannels = 2;
};

struct LayoutNode {
  std::string_view name;
  std::string_view typeName;
  std::int8_t channelSpec;
  std::uint8_t inputBus;
  std::uint8_t outputBus;
  std::uint32_t bandCount = 0;
  std::uint32_t bassMask = 0;
  std::uint32_t spatialInputChannels = 0;
  std::uint32_t spatialMask = 0;
  std::vector<std::uint8_t> matrixRoutes;
};

static std::uint32_t layoutParameter(const PackedParameters &packed, std::string_view key,
    std::string_view arrayKey = {}, std::size_t index = 0) {
  for (auto i = std::size_t{0}; i < packed.floats.size(); ++i) {
    const auto &element = packed.definition->elements[i];
    if ((!arrayKey.empty() && element.arrayKey == arrayKey && element.containerIndex == index) ||
        (arrayKey.empty() && element.directKey == key))
      return static_cast<std::uint32_t>(std::max(0.0F, packed.floats[i]));
  }
  return 0;
}

static std::uint32_t channelSpecWidth(std::int8_t spec) {
  if (spec >= 16) return static_cast<std::uint32_t>(spec - 16) * 2u + 2u;
  return spec >= 0 ? static_cast<std::uint32_t>(spec) + 1u : 2u;
}

static std::uint32_t bitWidth(std::uint32_t mask) {
  return mask == 0 ? 0u : 32u - static_cast<std::uint32_t>(std::countl_zero(mask));
}

static const char *unsupportedHostPluginReason(std::string_view typeName) {
  if (typeName == "NetworkSendPlugin" || typeName == "NetworkReceivePlugin")
    return "Live network audio send and receive are not supported";
  if (typeName == "SoundFontPlayerPlugin")
    return "MIDI input and performance are not supported";
  return nullptr;
}

static bool supportsTimedToggle(std::string_view name) {
  return name == "Just Intonation" || name == "Mode Swap" || name == "Swing";
}

static const char *formatBypassReason(std::string_view name, float sampleRate,
                                      std::int8_t channelSpec, std::uint32_t maxChannels) {
  if (name == "Just Intonation") {
    if (sampleRate != 48000 && sampleRate != 96000)
      return "requires a DSP sample rate of 48 or 96 kHz";
  } else if (name == "Mode Swap" || name == "Swing" || name == "Speaker Virtualizer") {
    constexpr std::array rates{44100, 48000, 88200, 96000, 176400, 192000};
    if (std::ranges::find(rates, sampleRate) == rates.end() &&
        !(name == "Mode Swap" && (sampleRate == 352800 || sampleRate == 384000)))
      return name == "Mode Swap" ? "requires 44.1 or 48 kHz, or their 2x, 4x or 8x rates" :
                                   "requires 44.1 or 48 kHz, or their 2x or 4x rates";
    if (name == "Swing") return nullptr;
    if (name == "Speaker Virtualizer" && maxChannels < 2) return "requires an available stereo pair";
  } else if (name == "Room Tuning Reverb") {
    if (maxChannels < 2) return "requires an available stereo pair";
  } else return nullptr;
  // The default pair also selects the sole channel on a mono bus. Explicit
  // single channels and All do not select a stereo pair, even on a stereo bus.
  if (channelSpec != -1 && (channelSpec < 16 || channelSpecWidth(channelSpec) > maxChannels))
    return "requires the default channel selection or an available stereo pair";
  return nullptr;
}

static bool supportsPreparedAsset(std::string_view name) {
  return supportsGeneratedFirAsset(name) || name == "IR Reverb" || name == "Room Tuning Reverb" ||
      name == "Bass Management" || name == "Room EQ" || name == "Crosstalk Cancellation" ||
      name == "Distortion Correction" || name == "SoundFont Note Player" || name == "Speaker Virtualizer";
}

static PresetChannelLayout inferPresetChannelLayout(yyjson_val *pipelineValue, float sampleRate) {
  auto nodes = std::vector<LayoutNode>{};
  auto layout = PresetChannelLayout{};
  auto needsStereoBands = false;
  auto insideSection = false;
  auto sectionEnabled = true;
  const auto count = yyjson_arr_size(pipelineValue);
  for (auto index = std::size_t{0}; index < count; ++index) {
    auto node = PresetNode{};
    auto error = std::string{};
    if (!normalizeNode(yyjson_arr_get(pipelineValue, index), index, node, error)) continue;
    if (node.name == "Section") {
      insideSection = true;
      sectionEnabled = node.enabled;
      continue;
    }
    const auto *definition = findDspByDisplayName(node.name);
    if (!node.enabled || (insideSection && !sectionEnabled) || definition == nullptr ||
        definition->visualizationOnly || unsupportedHostPluginReason(definition->typeName) != nullptr ||
        (definition->requiresExternalAssets && !supportsPreparedAsset(node.name))) continue;
    auto inputBus = std::uint8_t{0};
    auto outputBus = std::uint8_t{0};
    auto channelSpec = std::int8_t{-1};
    if (!parseBus(node.inputBus, inputBus) || !parseBus(node.outputBus, outputBus) ||
        !parseChannel(node.channel, channelSpec)) continue;
    if (formatBypassReason(node.name, sampleRate, channelSpec, 16u)) continue;
    auto packed = packDspParameters(*definition, node.parameters);
    if (!packed.error.empty()) continue;
    auto item = LayoutNode{.name = node.name, .typeName = definition->typeName, .channelSpec = channelSpec,
        .inputBus = inputBus, .outputBus = outputBus, .bandCount = 0,
        .bassMask = 0, .spatialInputChannels = 0, .spatialMask = 0, .matrixRoutes = {}};
    layout.processingChannels = std::max(layout.processingChannels, channelSpecWidth(channelSpec));
    if (node.name == "Matrix") {
      item.matrixRoutes = std::move(packed.bytes);
      for (auto offset = std::size_t{4}; offset + 2 < item.matrixRoutes.size(); offset += 3) {
        const auto routeWidth = std::max(item.matrixRoutes[offset], item.matrixRoutes[offset + 1]) + 1u;
        if (channelSpec == -2) layout.processingChannels = std::max(layout.processingChannels, routeWidth);
      }
    } else if (node.name == "Channel Divider" || node.name == "FIR Crossover") {
      item.bandCount = std::clamp(layoutParameter(packed, "bc"), 2u, 4u);
      if (channelSpec == -2) {
        needsStereoBands = true;
        layout.processingChannels = std::max(layout.processingChannels, item.bandCount * 2u);
      }
    } else if (node.name == "Spatial Mapper") {
      const auto localWidth = selectedProcessingChannels(channelSpec, 16u);
      item.spatialInputChannels = std::min(localWidth, std::clamp(layoutParameter(packed, "ic"), 1u, 16u));
      for (auto parameter = std::size_t{0}; parameter < packed.floats.size(); ++parameter) {
        const auto &element = packed.definition->elements[parameter];
        if (element.arrayKey != "dm" && element.arrayKey != "fm" && element.arrayKey != "rm") continue;
        const auto input = element.containerIndex % 16u;
        const auto output = element.containerIndex / 16u;
        if (input < item.spatialInputChannels && output < localWidth && packed.floats[parameter] != 0.0F)
          item.spatialMask |= 1u << output;
      }
      if (channelSpec == -2) layout.processingChannels = std::max(layout.processingChannels,
          std::max(item.spatialInputChannels, bitWidth(item.spatialMask)));
    } else if (node.name == "Bass Management") {
      item.bassMask = layoutParameter(packed, "su");
      for (auto channel = std::size_t{0}; channel < 16; ++channel) {
        const auto role = layoutParameter(packed, {}, "ro", channel);
        const auto routes = layoutParameter(packed, {}, "rt", channel);
        item.bassMask |= routes;
        if (role == 1u || role == 2u || routes != 0u)
          layout.processingChannels = std::max(layout.processingChannels,
              static_cast<std::uint32_t>(channel + 1u));
      }
      layout.processingChannels = std::max(layout.processingChannels, bitWidth(item.bassMask));
    }
    nodes.push_back(std::move(item));
  }
  // The band splitters require stereo pairs even when a later node addresses
  // an odd final channel. The padding channel is not itself a preset output.
  if (needsStereoBands) layout.processingChannels += layout.processingChannels % 2u;
  layout.processingChannels = std::min(layout.processingChannels, 16u);

  auto busMasks = std::array<std::uint32_t, 5>{3u, 0u, 0u, 0u, 0u};
  for (const auto &node : nodes) {
    const auto source = busMasks[node.inputBus];
    const auto first = firstSelectedChannel(node.channelSpec);
    const auto selection = node.channelSpec == -2 ?
        ((1u << layout.processingChannels) - 1u) :
        ((1u << selectedProcessingChannels(node.channelSpec, layout.processingChannels)) - 1u) << first;
    auto result = source;
    if (node.name == "Matrix") {
      result = source & ~selection;
      for (auto offset = std::size_t{4}; offset + 2 < node.matrixRoutes.size(); offset += 3) {
        const auto localWidth = selectedProcessingChannels(node.channelSpec, layout.processingChannels);
        if (node.matrixRoutes[offset] >= localWidth || node.matrixRoutes[offset + 1] >= localWidth)
          continue;
        const auto input = first + node.matrixRoutes[offset];
        const auto output = first + node.matrixRoutes[offset + 1];
        if (input < layout.processingChannels && output < layout.processingChannels &&
            (selection & (1u << input)) != 0)
          result |= 1u << output;
      }
    } else if (node.spatialInputChannels != 0) {
      // Spatial Mapper replaces its selected input lanes. Higher lanes without
      // a matrix destination retain their dry input in the native processor.
      const auto inputs = ((1u << node.spatialInputChannels) - 1u) << first;
      result = (source & ~inputs) | (node.spatialMask << first);
    } else if (node.bandCount != 0 && node.channelSpec == -2) {
      // Both splitters replace the full bus and clear lanes beyond their bands.
      result = (1u << (node.bandCount * 2u)) - 1u;
    } else if (node.name == "Bass Management" && source != 0) {
      result |= node.bassMask;
    } else if (node.name == "DC Offset" || node.name == "Hum Generator") {
      result |= selection;
    } else if (node.name == "Oscillator" || node.typeName == "SFZNotePlayerPlugin") {
      result |= node.channelSpec == -2 ? 3u : selection;
    } else if (node.channelSpec >= 0) {
      // An explicit channel address declares a bus lane even when its input is silent.
      result |= selection;
    }
    if (node.inputBus == node.outputBus) busMasks[node.outputBus] = result;
    else busMasks[node.outputBus] |= result & selection;
  }
  layout.outputChannels = std::clamp(bitWidth(busMasks[0]), 1u, 16u);
  return layout;
}

static bool replacePackedParameter(PackedParameters &packed,
                                   std::string_view key, float value) {
  const auto elements = packed.definition->elements;
  const auto match = std::ranges::find(elements, key,
                                       &ParameterElement::directKey);
  if (match == elements.end()) {
    return false;
  }
  packed.floats[static_cast<std::size_t>(
      std::distance(elements.begin(), match))] = value;
  return true;
}

static float packedHeadBlock(std::uint32_t headBlock) {
  switch (headBlock) {
  case 0u:
    return 0.0F;
  case 128u:
    return 1.0F;
  case 256u:
    return 2.0F;
  case 512u:
    return 3.0F;
  case 1024u:
    return 4.0F;
  default:
    return 1.0F;
  }
}

static void writeUint32(std::span<std::uint8_t> bytes, std::size_t offset, std::uint32_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xffu);
  bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8u) & 0xffu);
  bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16u) & 0xffu);
  bytes[offset + 3] = static_cast<std::uint8_t>((value >> 24u) & 0xffu);
}

static std::vector<std::uint8_t> buildDescriptor(std::span<const ActiveNode> nodes) {
  auto descriptor = std::vector<std::uint8_t>(
      kPipelineDescriptorHeaderBytes + nodes.size() * kPipelineDescriptorNodeBytes, 0);
  writeUint32(descriptor, 0, kPipelineDescriptorVersion);
  writeUint32(descriptor, 4, static_cast<std::uint32_t>(nodes.size()));
  for (auto index = std::size_t{0}; index < nodes.size(); ++index) {
    const auto offset = kPipelineDescriptorHeaderBytes + index * kPipelineDescriptorNodeBytes;
    writeUint32(descriptor, offset, nodes[index].instance);
    descriptor[offset + 4] = nodes[index].enabled;
    descriptor[offset + 5] = nodes[index].inputBus;
    descriptor[offset + 6] = nodes[index].outputBus;
    descriptor[offset + 7] = static_cast<std::uint8_t>(nodes[index].channelSpec);
    descriptor[offset + 8] = 1;
  }
  return descriptor;
}

static yyjson_val *findPipelineRoot(yyjson_val *root) {
  if (yyjson_is_arr(root)) {
    return root;
  }
  if (!yyjson_is_obj(root)) {
    return nullptr;
  }
  auto *pipeline = objectMember(root, "pipeline");
  if (pipeline != nullptr) {
    return yyjson_is_arr(pipeline) ? pipeline : nullptr;
  }
  auto *plugins = objectMember(root, "plugins");
  return yyjson_is_arr(plugins) ? plugins : nullptr;
}

static bool isHostedPlugin(std::string_view name) {
  return name == "VST 3" || name == "Audio Unit";
}

bool canRetainBypassedEffect(std::string_view name) {
  return supportsTimedToggle(name) || isHostedPlugin(name) || name == "Room Tuning Reverb" ||
      name == "Speaker Virtualizer";
}

bool acceptsRemoteEffect(std::string_view name) {
  if (name == "Section") return true;
  const auto *def = findDspByDisplayName(name);
  if (!def || unsupportedHostPluginReason(def->typeName)) return false;
  // EffeTune resends meters with every chain edit. The preset retains them while the DSP skips them.
  if (def->visualizationOnly) return true;
  return !def->requiresExternalAssets || supportsPreparedAsset(name);
}

static std::string shortPipeline(std::string_view recipe, bool remote = false) {
  const auto source = JsonDocument(yyjson_read(recipe.data(), recipe.size(), 0));
  auto *nodes = findPipelineRoot(yyjson_doc_get_root(source.get()));
  if (!nodes) throw std::invalid_argument("preset has no pipeline");
  const auto doc = std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)>(
      yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free);
  auto *array = yyjson_mut_arr(doc.get());
  for (std::size_t index = 0; index < yyjson_arr_size(nodes); ++index) {
    auto node = PresetNode{};
    auto error = std::string{};
    if (!normalizeNode(yyjson_arr_get(nodes, index), index, node, error)) throw std::invalid_argument(error);
    if (remote && isHostedPlugin(node.name)) continue;
    auto *item = node.parameters ? yyjson_val_mut_copy(doc.get(), node.parameters) : yyjson_mut_obj(doc.get());
    const auto put = [&](const char *key, yyjson_mut_val *value) {
      yyjson_mut_obj_put(item, yyjson_mut_str(doc.get(), key), value);
    };
    put("nm", yyjson_mut_strn(doc.get(), node.name.data(), node.name.size()));
    put("en", yyjson_mut_bool(doc.get(), node.enabled));
    if (node.inputBus) put("ib", yyjson_val_mut_copy(doc.get(), node.inputBus));
    if (node.outputBus) put("ob", yyjson_val_mut_copy(doc.get(), node.outputBus));
    if (node.channel && !yyjson_is_null(node.channel)) put("ch", yyjson_val_mut_copy(doc.get(), node.channel));
    yyjson_mut_arr_append(array, item);
  }
  const auto encoded = std::unique_ptr<char, decltype(&std::free)>(
      yyjson_mut_val_write(array, 0, nullptr), std::free);
  if (!encoded) throw std::runtime_error("cannot encode remote pipeline");
  return encoded.get();
}

std::string remotePipeline(std::string_view recipe) {
  return shortPipeline(recipe, true);
}

std::string restoreHostedPlugins(std::string_view recipe, std::string edited) {
  const auto original = JsonDocument(yyjson_read(recipe.data(), recipe.size(), 0));
  auto *nodes = findPipelineRoot(yyjson_doc_get_root(original.get()));
  if (!nodes) throw std::invalid_argument("preset has no pipeline");
  auto result = std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)>(nullptr, yyjson_mut_doc_free);
  for (auto index = std::size_t{}; index < yyjson_arr_size(nodes); ++index) {
    auto *stage = yyjson_arr_get(nodes, index);
    auto node = PresetNode{};
    auto error = std::string{};
    if (!normalizeNode(stage, index, node, error)) throw std::invalid_argument(error);
    if (!isHostedPlugin(node.name)) continue;
    if (!result) {
      const auto input = JsonDocument(yyjson_read(edited.data(), edited.size(), 0));
      result.reset(yyjson_doc_mut_copy(input.get(), nullptr));
      if (!result) throw std::runtime_error("cannot copy edited pipeline");
    }
    // The editor may have shortened the chain. Keep trailing local stages
    // in their original order, including state bodies unknown to PipeTune.
    auto *array = yyjson_mut_doc_get_root(result.get());
    if (!yyjson_mut_arr_insert(array, yyjson_val_mut_copy(result.get(), stage),
                               std::min(index, yyjson_mut_arr_size(array))))
      throw std::runtime_error("cannot retain hosted plug-in state");
  }
  if (!result) return edited;
  const auto encoded = std::unique_ptr<char, decltype(&std::free)>(
      yyjson_mut_write(result.get(), 0, nullptr), std::free);
  if (!encoded) throw std::runtime_error("cannot encode edited pipeline");
  return encoded.get();
}

DspPipeline::DspPipeline(std::unique_ptr<Impl> implementation)
    : implementation_(std::move(implementation)) {}

DspPipeline::~DspPipeline() = default;
DspPipeline::DspPipeline(DspPipeline &&other) noexcept = default;
DspPipeline &DspPipeline::operator=(DspPipeline &&other) noexcept = default;

ProcessStatus DspPipeline::process(std::span<float> planarSamples, std::uint32_t channelCount,
                                   std::uint32_t frameCount, double timeSeconds) noexcept {
  if (implementation_ == nullptr || channelCount == 0 ||
      channelCount > implementation_->maxChannels || frameCount == 0 ||
      frameCount > implementation_->maxFrames || !std::isfinite(timeSeconds) ||
      planarSamples.size() != static_cast<std::size_t>(channelCount) * frameCount) {
    return ProcessStatus::invalidBuffer;
  }
  if (implementation_->bypass) {
    return ProcessStatus::ok;
  }
  const auto &api = *dspBackendApi(*implementation_->backend).live;
  auto &impl = *implementation_;
  if (impl.mailbox.load(std::memory_order_acquire) & Impl::dirty) {
    impl.reader = impl.mailbox.exchange(impl.reader, std::memory_order_acq_rel) & ~Impl::dirty;
    for (const auto &edit : impl.buffers[impl.reader]) {
      if (impl.appliedEdits[edit.index] == edit.revision) continue;
      if (api.instanceSetParams(impl.engine, edit.instance, edit.values.data(), edit.values.size(), edit.hash, 0) != ET_OK)
        return ProcessStatus::dspError;
      impl.appliedEdits[edit.index] = edit.revision;
    }
  }
  auto *arena = api.arenaCombinedPtr(implementation_->engine);
  if (arena == nullptr) {
    return ProcessStatus::dspError;
  }
  const auto byteCount = planarSamples.size_bytes();
  std::memcpy(arena, planarSamples.data(), byteCount);
  const auto status =
      api.pipelineProcess(implementation_->engine, channelCount, frameCount,
                          timeSeconds, 0);
  if (status != ET_OK) {
    return ProcessStatus::dspError;
  }
  std::memcpy(planarSamples.data(), arena, byteCount);
  impl.transition.apply(planarSamples, channelCount, frameCount, frameCount, 0, 0, impl.fadeFrames());
  impl.rendered = true;
  return ProcessStatus::ok;
}

ProcessStatus DspPipeline::reset() noexcept {
  if (implementation_ == nullptr) {
    return ProcessStatus::dspError;
  }
  if (implementation_->bypass) {
    return ProcessStatus::ok;
  }
  const auto &api = *dspBackendApi(*implementation_->backend).live;
  if (api.engineReset(implementation_->engine) != ET_OK) return ProcessStatus::dspError;
  implementation_->transition = AudioTransitionSilencer(0);
  implementation_->rendered = false;
  for (auto &sfz : implementation_->sfzEventInstances)
    if (primeSfzEvent(api, implementation_->engine, sfz,
            implementation_->sampleRate, implementation_->maxFrames) != ET_OK)
      return ProcessStatus::dspError;
  return ProcessStatus::ok;
}

std::uint32_t DspPipeline::maxChannels() const noexcept {
  return implementation_ == nullptr ? 0 : implementation_->maxChannels;
}

std::uint32_t DspPipeline::outputChannelCount() const noexcept {
  return implementation_ == nullptr ? 0 : implementation_->outputChannelCount;
}

float DspPipeline::sampleRate() const noexcept {
  return implementation_ == nullptr ? 0.0F : implementation_->sampleRate;
}

std::uint32_t DspPipeline::maxFrames() const noexcept {
  return implementation_ == nullptr ? 0 : implementation_->maxFrames;
}

std::uint32_t DspPipeline::latencyFrames() const noexcept {
  return implementation_ == nullptr ? 0 : implementation_->latencyFrames.load(std::memory_order_acquire);
}

std::size_t DspPipeline::activePluginCount() const noexcept {
  return implementation_ == nullptr ? 0 : implementation_->activePluginCount.load();
}

std::optional<DspBackendKind> DspPipeline::backendKind() const noexcept {
  if (implementation_ == nullptr || implementation_->backend == nullptr) {
    return std::nullopt;
  }
  return implementation_->backend->kind();
}

std::optional<DspBackendVariant> DspPipeline::backendVariant() const noexcept {
  if (implementation_ == nullptr || implementation_->backend == nullptr) {
    return std::nullopt;
  }
  return implementation_->backend->variant();
}

bool DspPipeline::usesNativeDsp() const noexcept {
  return implementation_ != nullptr && !implementation_->bypass;
}

PipelineCreateResult
createBypassDspPipeline(const PipelineBuildOptions &options) {
  const auto validation = validateBuildOptions(options);
  if (!validation.empty()) {
    return {.pipeline = nullptr, .error = validation};
  }

  auto implementation = std::make_unique<DspPipeline::Impl>();
  implementation->bypass = true;
  implementation->sampleRate = options.sampleRate;
  implementation->maxChannels = options.inferChannelsFromPreset ? 2u : options.maxChannels;
  implementation->outputChannelCount = implementation->maxChannels;
  implementation->maxFrames = options.maxFrames;
  auto pipeline =
      std::unique_ptr<DspPipeline>(new DspPipeline(std::move(implementation)));
  return {.pipeline = std::move(pipeline), .error = {}};
}

static bool sameExcept(yyjson_val *left, yyjson_val *right,
                       std::initializer_list<std::string_view> ignored) {
  const auto subset = [ignored](yyjson_val *source, yyjson_val *target) {
    auto it = yyjson_obj_iter_with(source);
    while (auto *key = yyjson_obj_iter_next(&it)) {
      const auto field = std::string_view(yyjson_get_str(key), yyjson_get_len(key));
      if (std::ranges::find(ignored, field) != ignored.end()) continue;
      auto *other = yyjson_obj_getn(target, field.data(), field.size());
      if (!other || !yyjson_equals(yyjson_obj_iter_get_val(key), other)) return false;
    }
    return true;
  };
  return subset(left, right) && subset(right, left);
}

// These fixed-latency kernels stage their generated float layout without asset
// preparation, allocation, or a change to the pipeline's channel geometry.
static bool supportsLiveParameters(yyjson_val *before, yyjson_val *after) {
  const auto name = std::string_view(yyjson_get_str(yyjson_obj_get(after, "nm")));
  // Only frequency changes crossfade. A slope change resets the filters and
  // changing the band count can also change the inferred output width.
  if (name == "Channel Divider") return sameExcept(before, after, {"f1", "f2", "f3"});
  for (const auto *field : {"nm", "en", "ib", "ob", "ch"}) {
    auto *lhs = yyjson_obj_get(before, field), *rhs = yyjson_obj_get(after, field);
    if (lhs != rhs && (!lhs || !rhs || !yyjson_equals(lhs, rhs))) return false;
  }
  constexpr std::array names{"Volume", "Stereo Balance", "DC Offset", "Polarity Inversion", "Mute",
      "5Band PEQ", "15Band PEQ", "15Band GEQ", "Delay", "FDN Reverb"};
  return std::ranges::find(names, name) != names.end();
}

bool DspPipeline::updateParameters(const std::shared_ptr<const std::string> &recipe) {
  auto &impl = *implementation_;
  if (!impl.presetRecipe || !recipe) return false;
  const auto beforeText = shortPipeline(*impl.presetRecipe);
  const auto afterText = shortPipeline(*recipe);
  const auto before = JsonDocument(yyjson_read(beforeText.data(), beforeText.size(), 0));
  const auto after = JsonDocument(yyjson_read(afterText.data(), afterText.size(), 0));
  auto *oldList = yyjson_doc_get_root(before.get()), *newList = yyjson_doc_get_root(after.get());
  if (yyjson_arr_size(oldList) != yyjson_arr_size(newList)) return false;
  auto updates = impl.acceptedEdits;
  auto dirty = false;
  for (std::size_t index = 0; index < yyjson_arr_size(newList); ++index) {
    auto *oldNode = yyjson_arr_get(oldList, index), *newNode = yyjson_arr_get(newList, index);
    if (yyjson_equals(oldNode, newNode)) continue;
    const auto &record = impl.records[index];
    const auto instance = record.route.instance;
    if (!instance || !supportsLiveParameters(oldNode, newNode)) return false;
    const auto *def = findDspByDisplayName(yyjson_get_str(yyjson_obj_get(newNode, "nm")));
    auto packed = packDspParameters(*def, newNode);
    if (!packed.error.empty()) throw std::invalid_argument(packed.error);
    if (packed.floats == packDspParameters(*def, oldNode).floats) continue;
    // Keep the mailbox key stable even when the display position changes.
    auto changed = LiveParameters{record.parameterIndex, instance, def->hash, std::move(packed.floats), impl.editRevision + 1};
    const auto existing = std::ranges::find(updates, record.parameterIndex, &LiveParameters::index);
    if (existing != updates.end()) *existing = std::move(changed);
    else updates.push_back(std::move(changed));
    dirty = true;
  }
  if (dirty) {
    impl.buffers[impl.writer] = updates;
    impl.acceptedEdits = std::move(updates);
    ++impl.editRevision;
    impl.writer = impl.mailbox.exchange(impl.writer | Impl::dirty, std::memory_order_acq_rel) & ~Impl::dirty;
  }
  impl.presetRecipe = recipe;
  return true;
}

std::shared_ptr<const std::string> DspPipeline::recipe() const noexcept {
  return implementation_->presetRecipe;
}

cardio::promise<PipelineLoadResult> DspPipeline::buildFromRecipe(
    std::shared_ptr<const std::string> presetRecipe,
    PipelineBuildOptions options,
    std::shared_ptr<const DspBackend> backend,
    PipelineLoadContext context, cardio::cancellation cancellation) {
  return DspPipelineEdit::build(std::move(presetRecipe), options, std::move(backend),
      std::move(context), cancellation, nullptr);
}

// Full builds and edits must run exactly the same asset validation, conversion,
// cache admission and source verification. An edit skips all other instances
// and never creates an engine.
cardio::promise<PipelineLoadResult> DspPipelineEdit::build(
    std::shared_ptr<const std::string> presetRecipe, PipelineBuildOptions options,
    std::shared_ptr<const DspBackend> backend, PipelineLoadContext context,
    cardio::cancellation cancellation, Data *edit) {
  co_await preparationCheckpoint(cancellation);
  const auto validation = validateBuildOptions(options);
  if (!validation.empty()) {
    co_return loadError(validation);
  }
  if (presetRecipe == nullptr || presetRecipe->empty() ||
      presetRecipe->size() > kMaximumPresetBytes) {
    co_return loadError("retained preset recipe is unavailable");
  }
  if (backend == nullptr) {
    co_return loadError("DSP backend is unavailable");
  }
  auto document = JsonDocument(
      yyjson_read(presetRecipe->data(), presetRecipe->size(), 0));
  if (document == nullptr) {
    co_return loadError("cannot parse preset JSON");
  }
  auto *pipelineValue = findPipelineRoot(yyjson_doc_get_root(document.get()));
  if (pipelineValue == nullptr) {
    co_return loadError("preset root must contain a pipeline or plugins array");
  }

  const auto layout = options.inferChannelsFromPreset ? inferPresetChannelLayout(pipelineValue, options.sampleRate) :
      PresetChannelLayout{options.maxChannels, options.maxChannels};
  options.maxChannels = layout.processingChannels;

  auto implementation = std::make_unique<DspPipeline::Impl>();
  const auto fail = [&implementation](std::string message, std::vector<PipelineWarning> warnings = {}) {
    return loadError(std::move(message), std::move(warnings), implementation->dependencyFiles);
  };
  implementation->sampleRate = options.sampleRate;
  implementation->maxChannels = options.maxChannels;
  implementation->outputChannelCount = layout.outputChannels;
  implementation->maxFrames = options.maxFrames;
  implementation->loadContext = context;
  implementation->inferChannels = options.inferChannelsFromPreset;
  auto measurementStore = MeasurementStore{context.measurementDirectory, {}};
  implementation->presetRecipe = std::move(presetRecipe);
  implementation->backend = std::move(backend);
  const auto &backendApi = dspBackendApi(*implementation->backend);
  const auto &api = *backendApi.live;
  if (!edit) {
    implementation->engine = api.engineCreate();
    if (implementation->engine == nullptr) {
      co_return fail("cannot create EffeTune DSP engine");
    }
    const auto prepareStatus =
        api.enginePrepare(implementation->engine, options.sampleRate,
                          options.maxChannels, options.maxFrames, 0);
    if (prepareStatus != ET_OK) {
      co_return fail("cannot prepare EffeTune DSP engine (status " +
                       std::to_string(prepareStatus) + ", rate " +
                       std::to_string(options.sampleRate) + ", channels " +
                       std::to_string(options.maxChannels) + ", frames " +
                       std::to_string(options.maxFrames) + ", required " +
                       std::to_string(backendApi.engineMemoryRequired(
                           options.sampleRate, options.maxChannels, options.maxFrames, 0)) +
                       ")");
    }
  }

  auto warnings = std::vector<PipelineWarning>();
  auto activeNodes = std::vector<ActiveNode>();
  auto disabledTimedEffects = std::vector<std::pair<std::size_t, std::string_view>>{};
  auto cachedAssetCount = std::size_t{0};
  auto preparedAssets = std::vector<std::shared_ptr<const SharedPreparedAsset>>{};
  auto sourceSnapshots = std::vector<AssetFileSnapshot>{};
  auto insideSection = false;
  auto sectionEnabled = true;
  const auto nodeCount = yyjson_arr_size(pipelineValue);
  implementation->records.resize(nodeCount);
  implementation->appliedEdits.resize(nodeCount);
  for (auto index = std::size_t{0}; index < nodeCount; ++index) {
    co_await preparationCheckpoint(cancellation);
    auto node = PresetNode{};
    auto normalizationError = std::string{};
    if (!normalizeNode(yyjson_arr_get(pipelineValue, index), index, node, normalizationError)) {
      co_return fail(std::move(normalizationError), std::move(warnings));
    }

    auto &entry = implementation->presetEntries.emplace_back(
        PresetEntry{std::string(node.name), PresetEntryState::ignored});
    if (node.name == "Section") {
      insideSection = true;
      sectionEnabled = node.enabled;
      entry.state = node.enabled ? PresetEntryState::enabled : PresetEntryState::off;
      continue;
    }
    if (isHostedPlugin(node.name)) {
      if (!node.enabled || (insideSection && !sectionEnabled)) entry.state = PresetEntryState::off;
      else warnings.push_back({.nodeIndex = index, .pluginName = std::string(node.name),
                                .reason = "external plug-ins are not supported"});
      continue;
    }
    const auto *definition = findDspByDisplayName(node.name);
    if (definition == nullptr) {
      warnings.push_back(
          {.nodeIndex = index,
           .pluginName = std::string(node.name),
           .reason = "not available in EffeTune's native DSP registry"});
      continue;
    }
    if (definition->visualizationOnly) {
      continue;
    }
    if (!node.enabled || (insideSection && !sectionEnabled)) {
      entry.state = PresetEntryState::off;
      if (!edit && sectionEnabled && supportsTimedToggle(node.name)) {
        auto route = ActiveNode{};
        route.enabled = false;
        if (parseBus(node.inputBus, route.inputBus) && parseBus(node.outputBus, route.outputBus) &&
            parseChannel(node.channel, route.channelSpec) &&
            !formatBypassReason(node.name, options.sampleRate, route.channelSpec, options.maxChannels)) {
          if (options.maxChannels == 1u) route.channelSpec = 0;
          implementation->records[index].route = route;
          disabledTimedEffects.emplace_back(index, definition->typeName);
        }
      }
      continue;
    }
    if (const auto *reason = unsupportedHostPluginReason(definition->typeName)) {
      warnings.push_back({.nodeIndex = index, .pluginName = std::string(node.name),
          .reason = reason});
      continue;
    }
    if (edit && edit->index != index) continue;
    auto &record = implementation->records[index];
    const auto snapshotStart = sourceSnapshots.size();
    const auto addFile = [&](const std::filesystem::path &file) {
      record.files.push_back(file);
      auto &all = implementation->dependencyFiles;
      if (std::ranges::find(all, file) == all.end()) all.push_back(file);
    };
    const auto crosstalk = node.name == "Crosstalk Cancellation";
    auto measured = CrosstalkMeasurements{};
    if (crosstalk) {
      auto ids = std::array<std::string, 4>{};
      constexpr auto keys = std::array{"ll", "lr", "rl", "rr"};
      for (std::size_t slot = 0; slot < keys.size(); ++slot) {
        auto *value = yyjson_obj_get(node.parameters, keys[slot]);
        if (yyjson_is_str(value)) ids[slot].assign(yyjson_get_str(value), yyjson_get_len(value));
      }
      measured = std::move(co_await loadCrosstalkMeasurementsAsync(measurementStore, ids, cancellation));
      for (const auto &file : measured.files) addFile(file);
      if (!measured.error.empty()) {
        if (measured.exceedsByteBudget)
          co_return fail(nodeError(index, measured.error), std::move(warnings));
        warnings.push_back({.nodeIndex = index, .pluginName = std::string(node.name), .reason = measured.error});
        continue;
      }
      for (const auto &[id, snapshot] : measurementStore.snapshots)
        if (std::ranges::find(measured.files, snapshot.path) != measured.files.end()) sourceSnapshots.push_back(snapshot);
    }
    const auto bassManagement = node.name == "Bass Management";
    const auto virtualizer = node.name == "Speaker Virtualizer";
    const auto roomTuning = node.name == "Room Tuning Reverb";
    const auto irReverb = roomTuning || node.name == "IR Reverb";
    const auto sfzPlayer = definition->typeName == "SFZNotePlayerPlugin";
    const auto roomEq = node.name == "Room EQ";
    const auto speakerCorrection = node.name == "Distortion Correction";
    const auto generatedAssetDsp = supportsPreparedAsset(node.name);
    if (definition->requiresExternalAssets && !generatedAssetDsp) {
      warnings.push_back({.nodeIndex = index,
                          .pluginName = std::string(node.name),
                          .reason = "requires external asset loading"});
      continue;
    }
    auto inputBus = std::uint8_t{0};
    auto outputBus = std::uint8_t{0};
    auto channelSpec = std::int8_t{-1};
    if (!parseBus(node.inputBus, inputBus) || !parseBus(node.outputBus, outputBus)) {
      co_return fail(nodeError(index, "buses must be integers from zero through four"),
                       std::move(warnings));
    }
    if (!parseChannel(node.channel, channelSpec)) {
      co_return fail(nodeError(index, "has an unsupported channel selection"),
                       std::move(warnings));
    }
    if (const auto *reason = formatBypassReason(node.name, options.sampleRate, channelSpec, options.maxChannels)) {
      warnings.push_back({.nodeIndex = index, .pluginName = std::string(node.name), .reason = reason});
      continue;
    }
    if (activeNodes.size() >= kMaximumInstances) {
      co_return fail("preset exceeds the native limit of 96 active DSP nodes",
                       std::move(warnings));
    }
    // EffeTune's default pair (-1) has no route on a mono bus.
    if (channelSpec == -1 && options.maxChannels == 1u) channelSpec = 0;

    if ((node.name == "Bass Extender" || node.name == "Adaptive Prediction") &&
        selectedProcessingChannels(channelSpec, options.maxChannels) > 2u) {
      co_return fail(
          nodeError(index, std::string(node.name) + " requires one or two selected processing channels"),
          std::move(warnings));
    }

    auto packed = packDspParameters(*definition, node.parameters);
    if (!packed.error.empty()) {
      co_return fail(nodeError(index, packed.error), std::move(warnings));
    }
    auto bassConfig = BassManagementConfig{};
    if (bassManagement) {
      if (channelSpec != -2) {
        co_return fail(nodeError(index, "Bass Management requires an explicit All channel selection"),
                         std::move(warnings));
      }
      bassConfig = decodeBassManagementConfig(packed, options.maxChannels);
      if (!bassConfig.error.empty()) co_return fail(nodeError(index, bassConfig.error), std::move(warnings));
    }
    auto generatedMemory = AssetMemoryReservation{};
    auto ownedAsset = PreparedDspAsset{};
    auto sharedAsset = std::shared_ptr<const SharedPreparedAsset>{};
    if (generatedAssetDsp) {
      if (!virtualizer && !irReverb && !sfzPlayer && !roomEq && !speakerCorrection) {
        try { generatedMemory = AssetMemoryReservation(512ull * 1024 * 1024, context.assetMemoryBytes); }
        catch (const std::exception &error) { co_return fail(nodeError(index, error.what()), std::move(warnings)); }
      }
      const auto processingChannels =
          selectedProcessingChannels(channelSpec, options.maxChannels);
      const auto firstChannel = firstSelectedChannel(channelSpec);
      const auto availableChannels = firstChannel < options.maxChannels &&
          processingChannels <= options.maxChannels - firstChannel ? processingChannels : 0u;
      if (speakerCorrection) {
        if (!replacePackedParameter(packed, "_scf", static_cast<float>(firstChannel)) ||
            !replacePackedParameter(packed, "_scc", static_cast<float>(availableChannels)))
          co_return fail(nodeError(index, "Distortion Correction channel parameters are unavailable"), std::move(warnings));
        auto loaded = std::move(co_await loadSpeakerCorrectionAsync(context.measurementDirectory,
            node.parameters, options.maxChannels, generatedMemory, context.assetMemoryBytes, cancellation));
        if (!loaded.file.empty()) addFile(loaded.file);
        if (loaded.snapshot) sourceSnapshots.push_back(std::move(*loaded.snapshot));
        if (loaded.checkedVolume) replacePackedParameter(packed, "dv", *loaded.checkedVolume);
        ownedAsset = std::move(loaded.asset);
      } else if (virtualizer || irReverb || sfzPlayer || roomEq) {
        const auto collect = [&](auto &loaded) {
          if (loaded.cacheHit) ++cachedAssetCount;
          for (const auto &file : loaded.files) addFile(file);
          for (auto &snapshot : loaded.snapshots) sourceSnapshots.push_back(std::move(snapshot));
          sharedAsset = std::move(loaded.prepared);
          return loaded.error;
        };
        auto error = std::string{};
        if (virtualizer) {
          auto loaded = std::move(co_await loadVirtualSpeakersAsync(node.parameters,
              static_cast<std::uint32_t>(options.sampleRate), context.assetCache, cancellation, context.assetMemoryBytes));
          error = collect(loaded);
        } else if (irReverb) {
          // Room Tuning stores the geometry in its IR. Its routing, head
          // partition and rate selection are fixed by the room plug-in.
          if (roomTuning && (!replacePackedParameter(packed, "cm", 2) ||
                             !replacePackedParameter(packed, "lt", packedHeadBlock(128)) ||
                             !replacePackedParameter(packed, "cr", 0)))
            co_return fail(nodeError(index, "Room Tuning Reverb parameters are unavailable"), std::move(warnings));
          auto loaded = std::move(co_await loadIrAssetAsync(context.effetuneDirectory, node.parameters,
              options.sampleRate, availableChannels, context.assetCache, cancellation, context.assetMemoryBytes, roomTuning));
          error = collect(loaded);
        } else if (sfzPlayer) {
          if (!availableChannels) co_return fail(nodeError(index, "selected SFZ processing channels are unavailable"), std::move(warnings));
          auto loaded = std::move(co_await loadSfzAssetAsync(context.effetuneDirectory, node.parameters,
              context.sfzMaximumBytes, context.assetCache, cancellation, context.assetMemoryBytes));
          error = collect(loaded);
        } else {
          auto loaded = std::move(co_await loadRoomAssetAsync(context.measurementDirectory, node.parameters,
              options.sampleRate, availableChannels, context.assetCache, cancellation, context.assetMemoryBytes));
          if (loaded.error.empty() && !replacePackedParameter(packed, "dy", static_cast<float>(loaded.channelDelaySamples)))
            co_return fail(nodeError(index, "Room EQ delay does not match the native catalog"), std::move(warnings));
          error = collect(loaded);
        }
        if (!error.empty()) co_return fail(nodeError(index, error), std::move(warnings));
        preparedAssets.push_back(sharedAsset);
        record.pin = sharedAsset->cachePin;
        for (const auto &diagnostic : sharedAsset->diagnostics)
          warnings.push_back({index, std::string(node.name), diagnostic, PresetEntryState::enabled});
      } else if (bassManagement) {
        ownedAsset = designBassManagementAsset(
            bassConfig, options.sampleRate, options.maxFrames, backendApi);
      } else if (crosstalk) {
        ownedAsset = designCrosstalkAsset(
            measured, node.parameters, options.sampleRate, processingChannels);
      } else {
        ownedAsset = designGeneratedFirAsset(
            node.name, node.parameters, options.sampleRate, processingChannels, backendApi);
      }
      generatedMemory.shrink(ownedAsset.payload.capacity());
      const auto &generatedAsset = sharedAsset ? sharedAsset->asset : ownedAsset;
      if (!generatedAsset.omissionReason.empty()) {
        warnings.push_back({.nodeIndex = index,
                            .pluginName = std::string(node.name),
                            .reason = generatedAsset.omissionReason});
        continue;
      }
      if (!generatedAsset.error.empty()) {
        co_return fail(nodeError(index, generatedAsset.error),
                         std::move(warnings));
      }
      if (!bassManagement && !irReverb && !sfzPlayer && !speakerCorrection && !generatedAsset.payload.empty() &&
          (!replacePackedParameter(
               packed, "lt", packedHeadBlock(generatedAsset.info.head_block)) ||
           !replacePackedParameter(
               packed, "fd",
               static_cast<float>(generatedAsset.filterDelaySamples)) ||
           (node.name == "FIR Crossover" &&
            !replacePackedParameter(
                packed, "bc", static_cast<float>(generatedAsset.bandCount))))) {
        co_return fail(
            nodeError(index, "generated FIR parameters do not match the native catalog"),
            std::move(warnings));
      }
    }

    const auto &generatedAsset = sharedAsset ? sharedAsset->asset : ownedAsset;
    auto assetInfo = generatedAsset.info;
    auto sfzFixedBytes = std::uint64_t{0};
    if (sfzPlayer) {
      // The public asset estimate excludes instance preparation. Across the
      // supported 32..384 kHz range, 64 MiB bounds resampling tables, analyzer
      // frontends/models, voices and their preparation scratch. Account for
      // block planes and rate/channel-dependent delay lines separately.
      // https://github.com/Frieve-A/effetune/blob/v2.18.0/dsp/plugins/others/sfz/engine.h
      sfzFixedBytes = 64ull * 1024 * 1024 + 32ull * options.maxFrames +
          8ull * static_cast<std::uint64_t>(std::ceil(options.sampleRate)) * (options.maxChannels + 2u);
      try {
        record.memory.resize(sfzFixedBytes, context.assetMemoryBytes);
      } catch (const std::exception &error) {
        co_return fail(nodeError(index, error.what()), std::move(warnings));
      }
    }
    if (sfzPlayer && !generatedAsset.payload.empty()) {
      const auto &payload = generatedAsset.payload;
      if (payload.size() < 80 || payload.size() > UINT32_MAX)
        co_return fail(nodeError(index, "invalid SFZ bank extent"), std::move(warnings));
      // The resident table's pool offset bounds the complete metadata prefix.
      auto poolOffset = std::uint32_t{0};
      for (auto byte = 0u; byte < 4u; ++byte)
        poolOffset |= static_cast<std::uint32_t>(payload[48u + byte]) << (8u * byte);
      const auto controlBytes = 32ull + 4ull * poolOffset;
      if (controlBytes > payload.size())
        co_return fail(nodeError(index, "invalid SFZ control metadata extent"), std::move(warnings));
      assetInfo.processing_channels = selectedProcessingChannels(channelSpec, options.maxChannels);
      auto additionalBytes = std::uint64_t{0};
      const auto status = backendApi.samplePlayerPreparationBytes(payload.data(), static_cast<std::uint32_t>(controlBytes),
          static_cast<std::uint32_t>(payload.size()), generatedAsset.formatTag, options.sampleRate,
          assetInfo.processing_channels, options.maxFrames, 0.0, &additionalBytes, ET_SAMPLE_PLAYER_NOTE);
      if (status != ET_OK)
        co_return fail(nodeError(index, "cannot determine native SFZ preparation memory"), std::move(warnings));
      if (additionalBytes > UINT32_MAX - payload.size())
        co_return fail(nodeError(index, "native SFZ footprint exceeds the transfer size limit"), std::move(warnings));
      const auto requiredBytes = payload.size() + additionalBytes;
      if (requiredBytes > std::min<std::uint64_t>(context.sfzMaximumBytes, definition->assetCapacities[0]))
        co_return fail(nodeError(index, "SFZ bank and native preparation require " + std::to_string(requiredBytes) +
            " bytes, exceeding the instrument budget"), std::move(warnings));
      // Shared and persistent caches retain only the portable serialized extent.
      assetInfo.footprint_bytes = static_cast<std::uint32_t>(requiredBytes);
      try {
        // Retain both the native bank and fixed instance reservation for the
        // entire engine lifetime, including overlap with a replacement engine.
        record.memory.resize(
            sfzFixedBytes + requiredBytes + 1024 * 1024, context.assetMemoryBytes);
      } catch (const std::exception &error) {
        co_return fail(nodeError(index, error.what()), std::move(warnings));
      }
    }

    if (generatedAssetDsp && !generatedAsset.payload.empty()) {
      try {
        // The footprint includes the native staging payload and convolution
        // buffers. Keep the admission probe's 1 MiB margin through warmup.
        if (!sfzPlayer)
          record.memory.resize(
              static_cast<std::uint64_t>(assetInfo.footprint_bytes) + 1024 * 1024,
              context.assetMemoryBytes);
      } catch (const std::exception &error) {
        co_return fail(nodeError(index, error.what()), std::move(warnings));
      }
    }
    record.snapshots.assign(sourceSnapshots.begin() + snapshotStart, sourceSnapshots.end());
    record.route = {0, inputBus, outputBus, channelSpec};
    if (generatedAssetDsp) {
      record.replaceable = !definition->structured.present && (!bassManagement || bassConfig.linear);
      record.parameters = packed.floats;
      record.info = assetInfo;
    }
    if (edit) {
      edit->shared = std::move(sharedAsset);
      edit->working = std::move(generatedMemory);
      edit->owned = std::move(ownedAsset);
      entry.state = PresetEntryState::enabled;
      continue;
    }

    const auto instance =
        api.instanceCreate(implementation->engine, definition->typeName.data());
    if (instance == 0) {
      co_return fail(nodeError(index, "cannot create native DSP instance"),
                       std::move(warnings));
    }
    const auto floatStatus =
        api.instanceSetParams(
            implementation->engine, instance, packed.floats.data(),
            static_cast<std::uint32_t>(packed.floats.size()),
            definition->hash, 0);
    if (floatStatus != ET_OK) {
      co_return fail(nodeError(index, "native DSP rejected packed parameters"),
                       std::move(warnings));
    }
    if (definition->structured.present) {
      const auto byteStatus = api.instanceSetParamBytes(
          implementation->engine, instance, packed.bytes.data(),
          static_cast<std::uint32_t>(packed.bytes.size()), definition->hash, 0);
      if (byteStatus != ET_OK) {
        co_return fail(nodeError(index, "native DSP rejected structured parameters"),
                         std::move(warnings));
      }
    }
    if (generatedAssetDsp && !generatedAsset.payload.empty()) {
      const auto assetStatus = api.instanceAssetCopy(
          implementation->engine, instance, 0u, &assetInfo,
          generatedAsset.payload.data(), generatedAsset.payload.size(),
          generatedAsset.formatTag);
      if (assetStatus != ET_OK) {
        co_return fail(
            nodeError(index, sfzPlayer ? "SoundFont Note Player rejected the prepared SFZ bank" :
                             bassManagement ? "Bass Management rejected the generated FIR asset" :
                                             "native DSP rejected the generated FIR asset"),
            std::move(warnings));
      }
      if (virtualizer || irReverb || sfzPlayer || roomEq || speakerCorrection || node.name == "Headphone EQ") {
        const auto width = sfzPlayer ? selectedProcessingChannels(channelSpec, options.maxChannels) :
                                      generatedAsset.info.processing_channels;
        auto silence = std::vector<float>(std::size_t{width} * options.maxFrames);
        const auto frameBudget = generatedAsset.warmupFrames ? static_cast<std::uint64_t>(generatedAsset.warmupFrames) + options.maxFrames :
            static_cast<std::uint64_t>(std::max(4096u, generatedAsset.info.frames)) * generatedAsset.info.channels * 16u;
        auto processed = std::uint64_t{0};
        while (api.instanceAssetState(implementation->engine, instance, 0u) == ET_ASSET_STATE_PREPARING &&
               processed < frameBudget) {
          std::fill(silence.begin(), silence.end(), 0.0F);
          if (api.instanceProcess(implementation->engine, instance, silence.data(), width, options.maxFrames,
                                  processed / static_cast<double>(options.sampleRate)) != ET_OK) break;
          processed += options.maxFrames;
          if ((processed / options.maxFrames) % 32u == 0u) co_await preparationCheckpoint(cancellation);
        }
        if (api.instanceAssetState(implementation->engine, instance, 0u) != ET_ASSET_STATE_ACTIVE ||
            api.instanceReset(implementation->engine, instance) != ET_OK)
          co_return fail(nodeError(index, std::string(node.name) + " preparation did not reach ACTIVE"), std::move(warnings));
      }
    }
    if (sfzPlayer) {
      const auto elements = definition->elements;
      const auto detection = std::ranges::find(elements, "dt", &ParameterElement::directKey);
      const auto preview = std::ranges::find(elements, "pm", &ParameterElement::directKey);
      if (detection == elements.end() || preview == elements.end())
        co_return fail(nodeError(index, "SFZ detection parameters are unavailable"), std::move(warnings));
      if (packed.floats[std::distance(elements.begin(), detection)] == 1.0F) {
        auto &sfz = implementation->sfzEventInstances.emplace_back(SfzEventInstance{
            instance, selectedProcessingChannels(channelSpec, options.maxChannels), definition->hash,
            std::move(packed.floats), static_cast<std::size_t>(std::distance(elements.begin(), preview))});
        if (primeSfzEvent(api, implementation->engine, sfz, options.sampleRate, options.maxFrames) != ET_OK)
          co_return fail(nodeError(index, "SFZ Event analysis initialization failed"), std::move(warnings));
      }
    }
    record.parameterIndex = index;
    record.route.instance = instance;
    activeNodes.push_back(record.route);
    entry.state = PresetEntryState::enabled;
  }

  if (!edit) {
    // A first enable must not replace unrelated delay lines. Allocate only
    // after the active kernels have their slots and before audio starts.
    // Off stages are absent from the initial descriptor and latency count.
    for (const auto &[index, type] : disabledTimedEffects) {
      co_await preparationCheckpoint(cancellation);
      auto &record = implementation->records[index];
      record.route.instance = api.instanceCreate(implementation->engine, type.data());
      if (!record.route.instance) break;
      record.parameterIndex = index;
    }
    const auto descriptor = buildDescriptor(activeNodes);
    const auto descriptorStatus = api.pipelineConfigure(
        implementation->engine, descriptor.data(), static_cast<std::uint32_t>(descriptor.size()));
    if (descriptorStatus != ET_OK) {
      co_return fail("EffeTune rejected the native pipeline descriptor", std::move(warnings));
    }
    implementation->latencyFrames =
        api.pipelineLatency(implementation->engine);
    implementation->activePluginCount = activeNodes.size();
  }
  for (const auto &warning : warnings)
    implementation->presetEntries[warning.nodeIndex].diagnostics.push_back(warning.reason);

  co_await preparationCheckpoint(cancellation);
  try {
    const auto verification = AssetMemoryReservation(sourceSnapshots.empty() ? 0 : 128 * 1024, context.assetMemoryBytes);
    co_await verifyAssetSnapshots(sourceSnapshots, cancellation);
  } catch (const cardio::canceled_exception &) { throw; }
  catch (const std::exception &error) { co_return fail(error.what(), std::move(warnings)); }
  if (edit) {
    edit->candidate = std::move(implementation);
    co_return PipelineLoadResult{};
  }
  auto pipeline = std::unique_ptr<DspPipeline>(new DspPipeline(std::move(implementation)));
  auto files = std::vector<std::filesystem::path>(pipeline->dependencyFiles().begin(), pipeline->dependencyFiles().end());
  co_return PipelineLoadResult{.pipeline = std::move(pipeline), .warnings = std::move(warnings), .dependencyFiles = std::move(files),
          .cachedAssetCount = cachedAssetCount, .error = {}};
}

// A bus change does not identify a new effect. Every other normalized field
// (including channel selection, enabled state and asset IDs) must still match.
static bool sameEffect(yyjson_val *left, yyjson_val *right) {
  return sameExcept(left, right, {"ib", "ob"});
}

bool DspPipelineEdit::Data::matchRoutes(yyjson_val *before, yyjson_val *after) {
  if (routes.empty() || routes.size() > kMaximumInstances) return false;
  auto used = std::array<bool, kMaximumInstances>{};
  auto nodes = std::vector<ActiveNode>{};
  for (auto i = std::size_t{}; i < routes.size(); ++i) {
    auto *node = yyjson_arr_get(after, i);
    if (!routes[i].instance) {
      if (!yyjson_equals(yyjson_arr_get(before, i), node)) return false;
      order.push_back(i);
      nodes.push_back(routes[i]);
      continue;
    }
    auto match = SIZE_MAX;
    for (auto j = std::size_t{}; j < routes.size(); ++j) {
      if (!routes[j].instance || !sameEffect(yyjson_arr_get(before, j), node)) continue;
      if (match != SIZE_MAX) return false;
      match = j;
    }
    if (match == SIZE_MAX || used[match]) return false;
    used[match] = true;
    auto route = routes[match];
    if (!parseBus(yyjson_obj_get(node, "ib"), route.inputBus) ||
        !parseBus(yyjson_obj_get(node, "ob"), route.outputBus)) return false;
    order.push_back(match);
    nodes.push_back(route);
  }
  routes = std::move(nodes);
  return true;
}

bool DspPipelineEdit::Data::prepareLatencyEdit(yyjson_val *before, yyjson_val *after) {
  auto &route = routes[index];
  if (!route.instance) return false;
  auto *oldNode = yyjson_arr_get(before, index), *newNode = yyjson_arr_get(after, index);
  auto *name = yyjson_obj_get(newNode, "nm");
  if (!yyjson_is_str(name) || (!yyjson_equals_str(name, "MD Simulator") &&
                                !supportsTimedToggle(yyjson_get_str(name)))) return false;
  for (const auto *key : {"nm", "ch", "ib", "ob"}) {
    auto *left = yyjson_obj_get(oldNode, key), *right = yyjson_obj_get(newNode, key);
    if (left != right && (!left || !right || !yyjson_equals(left, right))) return false;
  }
  const auto *definition = findDspByDisplayName(yyjson_get_str(name));
  auto previous = packDspParameters(*definition, oldNode);
  auto next = packDspParameters(*definition, newNode);
  if (!previous.error.empty() || !next.error.empty()) return false;
  const auto enabled = yyjson_is_true(yyjson_obj_get(newNode, "en"));
  timing = LatencyEdit{route.instance, definition->hash, std::move(previous.floats),
                       std::move(next.floats), enabled && !route.enabled};
  route.enabled = enabled;
  return true;
}

// A stale plan never changes the engine. Re-capture the actual kernel latencies
// and rebuild the delay lines once before falling back to a fresh pipeline.
bool DspPipeline::Impl::publishRoute(DspOwner owner, std::span<const std::uint8_t> descriptor,
                                     cardio::cancellation cancellation, const LatencyEdit *edit) {
  const auto &api = *dspBackendApi(*backend).live;
  const auto change = std::unique_ptr<pipetune_route_change, decltype(api.deleteRoute)>(
      api.newRoute(), api.deleteRoute);
  if (!change) return false;
  const auto stage = [&](const std::vector<float> &values) {
    return api.instanceSetParams(engine, edit->instance, values.data(), values.size(), edit->hash, 0);
  };
  for (auto attempt = 0; attempt < 2; ++attempt) {
    auto status = et_status{ET_ERR_STATE};
    if (!owner.run([&] {
          // MD Simulator reports staged latency immediately. Keep rendering
          // the old mode until its replacement compensation is ready.
          if (edit && (status = stage(edit->after)) != ET_OK) return;
          status = api.captureRoute(engine, change.get(),
              descriptor.empty() ? nullptr : descriptor.data(), descriptor.size());
          if (edit && stage(edit->before) != ET_OK) status = ET_ERR_STATE;
        }) || status != ET_OK || api.prepareRoute(change.get()) != ET_OK) return false;
    if (!owner.publish(cancellation, [&] {
          auto gate = std::uint32_t{};
          if (edit && edit->resume && (status = api.instanceReset(engine, edit->instance)) != ET_OK) return;
          if (edit && (status = stage(edit->after)) != ET_OK) return;
          status = api.publishRoute(engine, change.get(), &gate);
          if (status != ET_OK) {
            if (edit) stage(edit->before);
            return;
          }
          if (gate && rendered) transition.start(0, fadeFrames());
          latencyFrames.store(api.pipelineLatency(engine), std::memory_order_release);
        })) return false;
    if (status != ET_ERR_STATE) return status == ET_OK;
  }
  return false;
}

cardio::promise<bool> DspPipelineEdit::prepare(std::shared_ptr<const std::string> recipe,
    std::filesystem::path path, cardio::cancellation cancellation) {
  if (!data_) co_return false;
  auto &edit = *data_;
  const auto reload = !recipe;
  try {
    if (reload) {
      if (path.extension() != ".effetune_preset") co_return false;
      const auto bytes = std::move(co_await readAssetFile(path, kMaximumPresetBytes, cancellation));
      recipe = std::make_shared<const std::string>(bytes.begin(), bytes.end());
    }
    const auto before = shortPipeline(*edit.original);
    const auto after = shortPipeline(*recipe);
    const auto original = JsonDocument(yyjson_read(before.data(), before.size(), 0));
    const auto proposed = JsonDocument(yyjson_read(after.data(), after.size(), 0));
    auto *oldList = yyjson_doc_get_root(original.get()), *newList = yyjson_doc_get_root(proposed.get());
    if (yyjson_arr_size(oldList) != yyjson_arr_size(newList) ||
        yyjson_arr_size(newList) != edit.routes.size()) co_return false;
    if (edit.options.inferChannelsFromPreset) {
      const auto layout = inferPresetChannelLayout(newList, edit.options.sampleRate);
      if (layout.processingChannels != edit.options.maxChannels ||
          layout.outputChannels != edit.outputs) co_return false;
    }
    auto changes = std::size_t{};
    auto dependenciesChanged = false;
    auto parametersOnly = true;
    for (auto index = std::size_t{0}; index < edit.snapshots.size(); ++index) {
      auto *oldNode = yyjson_arr_get(oldList, index), *newNode = yyjson_arr_get(newList, index);
      auto changed = !yyjson_equals(oldNode, newNode);
      if (!changed && reload && !edit.snapshots[index].empty()) {
        try {
          const auto reservation = AssetMemoryReservation(128 * 1024, edit.context.assetMemoryBytes);
          co_await verifyAssetSnapshots(edit.snapshots[index], cancellation);
        } catch (const cardio::canceled_exception &) { throw; }
        catch (const std::exception &) { changed = dependenciesChanged = true; }
      }
      if (!changed) continue;
      ++changes;
      edit.index = index;
      if (!supportsLiveParameters(oldNode, newNode) || sameEffect(oldNode, newNode)) parametersOnly = false;
    }
    if (parametersOnly) {
      // This also handles a restored file with exactly the original digest.
      edit.index = SIZE_MAX;
    } else if (changes == 1 && edit.replaceable[edit.index] &&
               (!sameEffect(yyjson_arr_get(oldList, edit.index), yyjson_arr_get(newList, edit.index)) ||
                dependenciesChanged)) {
      auto *oldNode = yyjson_arr_get(oldList, edit.index), *newNode = yyjson_arr_get(newList, edit.index);
      for (const auto *key : {"nm", "en", "ib", "ob", "ch"}) {
        auto *left = yyjson_obj_get(oldNode, key), *right = yyjson_obj_get(newNode, key);
        if (left != right && (!left || !right || !yyjson_equals(left, right))) co_return false;
      }
      for (auto i = std::size_t{}; i < edit.routes.size(); ++i)
        if (i != edit.index && yyjson_equals(oldNode, yyjson_arr_get(oldList, i))) co_return false;
      const auto result = std::move(co_await build(recipe, edit.options, edit.backend, edit.context, cancellation, &edit));
      if (!result.error.empty() || !edit.candidate ||
          edit.candidate->presetEntries[edit.index].state != PresetEntryState::enabled) co_return false;
    } else {
      if (dependenciesChanged) co_return false;
      const auto timed = changes == 1 && edit.prepareLatencyEdit(oldList, newList);
      if (!timed && !edit.matchRoutes(oldList, newList)) co_return false;
    }
    if (reload) {
      const auto latest = std::move(co_await readAssetFile(path, kMaximumPresetBytes, cancellation));
      if (latest.size() != recipe->size() ||
          !std::equal(latest.begin(), latest.end(), reinterpret_cast<const std::uint8_t *>(recipe->data())))
        co_return false;
    }
    edit.proposed = std::move(recipe);
    co_return true;
  } catch (const cardio::canceled_exception &) { throw; }
  catch (const std::exception &) {
    // The normal loader supplies detailed validation errors and recovery paths.
    co_return false;
  }
}

bool DspPipelineEdit::commit(DspPipelineSlot &slot, DspOwner owner, cardio::cancellation cancellation) {
  if (!data_ || !data_->proposed || slot.stagedPrevious_ ||
      slot.activationSequence_.load() != data_->sequence) return false;
  auto &edit = *data_;
  auto &live = *slot.current_->implementation_;
  if (live.presetRecipe != edit.original || live.backend != edit.backend) return false;
  cancellation.throw_if_cancellation_requested();
  if (edit.timing) {
    auto &route = live.records[edit.index].route;
    const auto enabled = edit.routes[edit.index].enabled;
    auto descriptor = std::vector<std::uint8_t>{};
    if (enabled != route.enabled) {
      auto nodes = std::vector<ActiveNode>{};
      for (const auto &item : edit.routes) if (item.instance) nodes.push_back(item);
      descriptor = buildDescriptor(nodes);
    }
    if (!live.publishRoute(owner, descriptor, cancellation, &*edit.timing)) return false;
    if (enabled != route.enabled) {
      route.enabled = enabled;
      if (enabled) ++live.activePluginCount;
      else --live.activePluginCount;
      live.presetEntries[edit.index].state = enabled ? PresetEntryState::enabled : PresetEntryState::off;
    }
    live.presetRecipe = edit.proposed;
    return true;
  }
  if (!edit.order.empty()) {
    auto active = std::vector<ActiveNode>{};
    for (const auto &route : edit.routes) if (route.instance) active.push_back(route);
    const auto descriptor = buildDescriptor(active);
    auto records = std::vector<InstanceRecord>(edit.order.size());
    auto entries = std::vector<PresetEntry>(edit.order.size());
    if (!live.publishRoute(owner, descriptor, cancellation)) return false;
    for (auto i = std::size_t{}; i < edit.order.size(); ++i) {
      records[i] = std::move(live.records[edit.order[i]]);
      records[i].route = edit.routes[i];
      entries[i] = std::move(live.presetEntries[edit.order[i]]);
    }
    live.records = std::move(records);
    live.presetEntries = std::move(entries);
    live.presetRecipe = edit.proposed;
    return true;
  }
  if (!edit.candidate) return slot.updateParameters(edit.proposed);
  auto &next = *edit.candidate;
  if (next.maxChannels != live.maxChannels || next.outputChannelCount != live.outputChannelCount) return false;
  auto &previous = live.records[edit.index];
  auto &replacement = next.records[edit.index];
  const auto instance = previous.route.instance;
  const auto &name = next.presetEntries[edit.index].name;
  const auto *definition = findDspByDisplayName(name);
  const auto changedParameters = previous.parameters != replacement.parameters;
  if (!instance || !definition || !replacement.replaceable ||
      (name == "SoundFont Note Player" && changedParameters)) return false;
  auto files = std::vector<std::filesystem::path>{};
  for (auto i = std::size_t{0}; i < live.records.size(); ++i)
    for (const auto &file : (i == edit.index ? replacement : live.records[i]).files)
      if (std::ranges::find(files, file) == files.end()) files.push_back(file);

  const auto &api = *dspBackendApi(*live.backend).live;
  const auto change = std::unique_ptr<pipetune_asset_change, decltype(api.deleteAsset)>(api.newAsset(), api.deleteAsset);
  auto status = et_status{ET_ERR_STATE};
  if (!change || !owner.run([&] { status = api.captureAsset(live.engine, instance, change.get()); }) ||
      status != ET_OK) return false;
  const auto &asset = edit.shared ? edit.shared->asset : edit.owned;
  const auto clear = asset.payload.empty();
  if (api.prepareAsset(change.get(), clear ? nullptr : &replacement.info,
          clear ? nullptr : asset.payload.data(), asset.payload.size(), asset.formatTag) != ET_OK) return false;

  const auto channels = replacement.info.processing_channels;
  auto scratch = std::vector<float>(std::size_t{channels} * live.maxFrames);
  auto state = std::uint32_t{};
  if (!owner.publish(cancellation, [&] {
        // Bass Management and FIR kernels validate the bank against staged
        // parameters. Keep both calls in the same owner turn and restore the
        // old values if the bank cannot be published.
        const auto stage = [&](const InstanceRecord &record) {
          return api.instanceSetParams(live.engine, instance, record.parameters.data(),
              record.parameters.size(), definition->hash, 0);
        };
        if (changedParameters && (status = stage(replacement)) != ET_OK) return;
        status = api.applyAsset(live.engine, change.get());
        if (status != ET_OK && changedParameters) stage(previous);
        state = api.instanceAssetState(live.engine, instance, 0);
      }) || status != ET_OK) return false;
  // Some kernels finish work incrementally. Advance only the changed instance,
  // at most one quantum per handoff, even when the graph is sleeping.
  const auto budget = asset.warmupFrames ? static_cast<std::uint64_t>(asset.warmupFrames) + live.maxFrames :
      static_cast<std::uint64_t>(std::max(4096u, asset.info.frames)) * asset.info.channels * 16u;
  for (auto frames = std::uint64_t{}; state == ET_ASSET_STATE_PREPARING && frames < budget; frames += live.maxFrames) {
    std::fill(scratch.begin(), scratch.end(), 0.0F);
    if (!owner.run([&] {
          if (api.instanceAssetState(live.engine, instance, 0) == ET_ASSET_STATE_PREPARING)
            status = api.instanceProcess(live.engine, instance, scratch.data(), channels,
                live.maxFrames, frames / static_cast<double>(live.sampleRate));
          state = api.instanceAssetState(live.engine, instance, 0);
        }) || status != ET_OK) return false;
  }
  if (state != (clear ? ET_ASSET_STATE_NONE : ET_ASSET_STATE_ACTIVE)) return false;
  // The bank has been accepted. Reconcile the actual active latency even
  // when shutdown is requested after that point.
  owner.requests = nullptr;
  if (!live.publishRoute(owner, {}, {})) return false;
  replacement.parameterIndex = previous.parameterIndex;
  replacement.route.instance = instance;
  std::swap(previous, replacement);
  live.presetEntries[edit.index] = std::move(next.presetEntries[edit.index]);
  live.dependencyFiles = std::move(files);
  live.presetRecipe = next.presetRecipe;
  return true;
}

PipelineLoadResult loadDspPipeline(const std::filesystem::path &presetPath,
                                   const PipelineBuildOptions &options,
                                   const PipelineLoadContext &context) {
  auto backend = loadDspBackend(DspBackendKind::scalar);
  if (backend.backend == nullptr) {
    return loadError("scalar DSP backend is unavailable: " +
                     backend.error);
  }
  return loadDspPipeline(presetPath, options, std::move(backend.backend), context);
}

PipelineLoadResult
loadDspPipeline(const std::filesystem::path &presetPath,
                const PipelineBuildOptions &options,
                std::shared_ptr<const DspBackend> backend,
                const PipelineLoadContext &context) {
  return runPreparation<PipelineLoadResult>([&] {
    return loadDspPipelineAsync(presetPath, options, std::move(backend), context, {});
  });
}

cardio::promise<PipelineLoadResult> loadDspPipelineAsync(
    std::filesystem::path presetPath, PipelineBuildOptions options,
    std::shared_ptr<const DspBackend> backend, PipelineLoadContext context,
    cardio::cancellation cancellation) {
  co_await preparationCheckpoint(cancellation);
  if (presetPath.extension() != ".effetune_preset")
    co_return loadError("preset path must use the exact .effetune_preset extension");
  const auto validation = validateBuildOptions(options);
  if (!validation.empty()) co_return loadError(validation);
  auto recipe = std::shared_ptr<const std::string>{};
  try {
    const auto bytes = std::move(co_await readAssetFile(presetPath, kMaximumPresetBytes, cancellation));
    if (bytes.empty()) co_return loadError("preset file must contain between 1 byte and 8 MiB");
    recipe = std::make_shared<const std::string>(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  } catch (const cardio::canceled_exception &) { throw; }
  catch (const std::exception &error) {
    co_return loadError(std::string("cannot read preset file: ") + error.what());
  }
  auto loaded = std::move(co_await DspPipeline::buildFromRecipe(
      recipe, options, std::move(backend), std::move(context), cancellation));
  if (loaded.pipeline) {
    try {
      const auto latest = std::move(co_await readAssetFile(presetPath, kMaximumPresetBytes, cancellation));
      if (latest.size() != recipe->size() ||
          !std::equal(latest.begin(), latest.end(), reinterpret_cast<const std::uint8_t *>(recipe->data()))) {
        loaded.pipeline.reset();
        loaded.error = "preset changed during preparation";
      }
    } catch (const cardio::canceled_exception &) { throw; }
    catch (const std::exception &error) {
      loaded.pipeline.reset();
      loaded.error = std::string("preset changed during preparation: ") + error.what();
    }
  }
  co_return std::move(loaded);
}

PipelineLoadResult rebuildDspPipeline(const DspPipeline &source,
                                       const PipelineBuildOptions &options) {
  return rebuildDspPipeline(source, options, {});
}

PipelineLoadResult rebuildDspPipeline(const DspPipeline &source,
    const PipelineBuildOptions &options, std::shared_ptr<const DspBackend> backend) {
  return runPreparation<PipelineLoadResult>([&] {
    return rebuildDspPipelineAsync(source, options, std::move(backend), {});
  });
}

cardio::promise<PipelineLoadResult> rebuildDspPipelineAsync(const DspPipeline &source,
    PipelineBuildOptions options, std::shared_ptr<const DspBackend> backend, cardio::cancellation cancellation) {
  // This is deliberately an ordinary function: capture the recipe while the
  // caller protects the active source, then suspend before any heavy work.
  cancellation.throw_if_cancellation_requested();
  if (source.implementation_ == nullptr) return cardio::resolved(loadError("source DSP pipeline is unavailable"));
  if (source.implementation_->bypass) {
    auto created = createBypassDspPipeline(options);
    return cardio::resolved(PipelineLoadResult{.pipeline = std::move(created.pipeline),
                                              .warnings = {}, .error = std::move(created.error)});
  }
  if (!backend) backend = source.implementation_->backend;
  return DspPipeline::buildFromRecipe(source.implementation_->presetRecipe, options,
      std::move(backend), source.implementation_->loadContext, cancellation);
}

} // namespace pipetune
