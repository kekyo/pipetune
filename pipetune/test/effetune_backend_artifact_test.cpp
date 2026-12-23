/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include <effetune/abi.h>

#include "effetune_backend_abi.h"
#include "dsp_catalog.h"
#include "sfz/bank.h"

#include <dlfcn.h>

#if defined(__aarch64__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

static int failures = 0;

static_assert(EFFETUNE_DSP_ABI_VERSION == 1u);

static void check(bool condition, const char *message) {
  if (!condition) {
    std::fprintf(stderr, "EffeTune backend artifact check failed: %s\n", message);
    ++failures;
  }
}

template <typename Function>
static Function loadFunction(void *handle, const char *name) {
  dlerror();
  void *address = dlsym(handle, name);
  const char *error = dlerror();
  if (error != nullptr || address == nullptr) {
    std::fprintf(stderr, "Cannot load %s: %s\n", name,
                 error == nullptr ? "symbol is null" : error);
    ++failures;
    return nullptr;
  }
  static_assert(sizeof(Function) == sizeof(address));
  auto function = Function{};
  std::memcpy(&function, &address, sizeof(function));
  return function;
}

struct BackendApi {
  void *handle = nullptr;
  std::uint32_t (*abiVersion)() = nullptr;
  std::uint32_t (*buildFlags)() = nullptr;
  std::uint32_t (*backendVariant)() = nullptr;
  std::uint32_t (*kernelCount)() = nullptr;
  std::int32_t (*kernelName)(std::uint32_t, char *, std::uint32_t) = nullptr;
  std::uint32_t (*kernelParamsHash)(std::uint32_t) = nullptr;
  std::uint32_t (*kernelParamBytesCapacity)(std::uint32_t) = nullptr;
  std::uint32_t (*kernelAssetCapacity)(std::uint32_t, std::uint32_t) = nullptr;
  et_design_fft *(*designFftCreate)(std::uint32_t) = nullptr;
  void (*designFftDestroy)(et_design_fft *) = nullptr;
  float *(*designFftInput)(et_design_fft *) = nullptr;
  const float *(*designFftOutput)(const et_design_fft *) = nullptr;
  et_status (*designFftForward)(et_design_fft *) = nullptr;
  et_status (*designFftInverse)(et_design_fft *) = nullptr;
  et_engine (*engineCreate)() = nullptr;
  void (*engineDestroy)(et_engine) = nullptr;
  et_status (*enginePrepare)(et_engine, float, std::uint32_t, std::uint32_t,
                             std::uint32_t) = nullptr;
  et_instance (*instanceCreate)(et_engine, const char *) = nullptr;
  void (*instanceDestroy)(et_engine, et_instance) = nullptr;
  std::uint32_t (*instanceLatency)(et_engine, et_instance) = nullptr;
  et_status (*instanceSetSeed)(et_engine, et_instance, std::uint32_t,
                               std::uint32_t) = nullptr;
  et_status (*instanceSetParams)(et_engine, et_instance, const float *,
                                 std::uint32_t, std::uint32_t,
                                 std::uint32_t) = nullptr;
  et_status (*instanceProcess)(et_engine, et_instance, float *, std::uint32_t,
                               std::uint32_t, double) = nullptr;
  decltype(&pipetune_effetune_instance_asset_copy_v1) instanceAssetCopy = nullptr;
  decltype(&et_instance_asset_state) instanceAssetState = nullptr;
  decltype(&et_sample_player_preparation_bytes) samplePlayerPreparationBytes = nullptr;
  decltype(&et_instance_reset) instanceReset = nullptr;
  decltype(&et_pipeline_configure) pipelineConfigure = nullptr;
  decltype(&et_pipeline_latency) pipelineLatency = nullptr;
  decltype(&et_pipeline_process) pipelineProcess = nullptr;
  decltype(&et_arena_combined_ptr) arenaCombinedPtr = nullptr;
  et_status (*instanceRuntimeEvent)(et_engine, et_instance,
                                    et_runtime_event_state *) = nullptr;
};

static BackendApi loadBackend(const std::filesystem::path &path) {
  auto api = BackendApi{};
  api.handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (api.handle == nullptr) {
    const char *error = dlerror();
    std::fprintf(stderr, "Cannot load %s: %s\n", path.c_str(),
                 error == nullptr ? "unknown dynamic loader error" : error);
    ++failures;
    return api;
  }
  api.abiVersion =
      loadFunction<decltype(api.abiVersion)>(api.handle, "et_abi_version");
  api.buildFlags =
      loadFunction<decltype(api.buildFlags)>(api.handle, "et_build_flags");
  api.backendVariant = loadFunction<decltype(api.backendVariant)>(
      api.handle, "pipetune_effetune_backend_variant");
  api.kernelCount =
      loadFunction<decltype(api.kernelCount)>(api.handle, "et_kernel_count");
  api.kernelName =
      loadFunction<decltype(api.kernelName)>(api.handle, "et_kernel_name");
  api.kernelParamsHash = loadFunction<decltype(api.kernelParamsHash)>(
      api.handle, "et_kernel_params_hash");
  api.kernelParamBytesCapacity =
      loadFunction<decltype(api.kernelParamBytesCapacity)>(
          api.handle, "et_kernel_param_bytes_capacity");
  api.kernelAssetCapacity =
      loadFunction<decltype(api.kernelAssetCapacity)>(
          api.handle, "et_kernel_asset_capacity");
  api.designFftCreate = loadFunction<decltype(api.designFftCreate)>(
      api.handle, "et_design_fft_create");
  api.designFftDestroy = loadFunction<decltype(api.designFftDestroy)>(
      api.handle, "et_design_fft_destroy");
  api.designFftInput = loadFunction<decltype(api.designFftInput)>(
      api.handle, "et_design_fft_input");
  api.designFftOutput = loadFunction<decltype(api.designFftOutput)>(
      api.handle, "et_design_fft_output");
  api.designFftForward = loadFunction<decltype(api.designFftForward)>(
      api.handle, "et_design_fft_forward");
  api.designFftInverse = loadFunction<decltype(api.designFftInverse)>(
      api.handle, "et_design_fft_inverse");
  api.engineCreate =
      loadFunction<decltype(api.engineCreate)>(api.handle, "et_engine_create");
  api.pipelineConfigure = loadFunction<decltype(api.pipelineConfigure)>(api.handle, "et_pipeline_configure");
  api.pipelineLatency = loadFunction<decltype(api.pipelineLatency)>(api.handle, "et_pipeline_latency");
  api.pipelineProcess = loadFunction<decltype(api.pipelineProcess)>(api.handle, "et_pipeline_process");
  api.arenaCombinedPtr = loadFunction<decltype(api.arenaCombinedPtr)>(api.handle, "et_arena_combined_ptr");
  api.engineDestroy = loadFunction<decltype(api.engineDestroy)>(
      api.handle, "et_engine_destroy");
  api.enginePrepare = loadFunction<decltype(api.enginePrepare)>(
      api.handle, "et_engine_prepare");
  api.instanceCreate = loadFunction<decltype(api.instanceCreate)>(
      api.handle, "et_instance_create");
  api.instanceDestroy = loadFunction<decltype(api.instanceDestroy)>(
      api.handle, "et_instance_destroy");
  api.instanceLatency = loadFunction<decltype(api.instanceLatency)>(
      api.handle, "et_instance_latency");
  api.instanceSetSeed = loadFunction<decltype(api.instanceSetSeed)>(
      api.handle, "et_instance_set_seed");
  api.instanceSetParams = loadFunction<decltype(api.instanceSetParams)>(
      api.handle, "et_instance_set_params");
  api.instanceProcess = loadFunction<decltype(api.instanceProcess)>(
      api.handle, "et_instance_process");
  api.instanceRuntimeEvent = loadFunction<decltype(api.instanceRuntimeEvent)>(
      api.handle, "et_instance_runtime_event");
  api.instanceAssetCopy = loadFunction<decltype(api.instanceAssetCopy)>(
      api.handle, "pipetune_effetune_instance_asset_copy_v1");
  api.instanceAssetState = loadFunction<decltype(api.instanceAssetState)>(api.handle, "et_instance_asset_state");
  api.samplePlayerPreparationBytes = loadFunction<decltype(api.samplePlayerPreparationBytes)>(
      api.handle, "et_sample_player_preparation_bytes");
  api.instanceReset = loadFunction<decltype(api.instanceReset)>(api.handle, "et_instance_reset");
  return api;
}

static void closeBackend(BackendApi &api) {
  if (api.handle != nullptr) {
    check(dlclose(api.handle) == 0, "backend must close successfully");
    api.handle = nullptr;
  }
}

static std::string kernelName(const BackendApi &api, std::uint32_t index) {
  const auto length = api.kernelName(index, nullptr, 0);
  if (length < 0) {
    return {};
  }
  auto name = std::string(static_cast<std::size_t>(length) + 1u, '\0');
  const auto copied =
      api.kernelName(index, name.data(), static_cast<std::uint32_t>(name.size()));
  if (copied != length) {
    return {};
  }
  name.resize(static_cast<std::size_t>(length));
  return name;
}

static std::vector<float> renderImpulseSpectrum(const BackendApi &api) {
  constexpr auto fftSize = std::uint32_t{256};
  et_design_fft *fft = api.designFftCreate(fftSize);
  check(fft != nullptr, "design FFT must be constructible");
  if (fft == nullptr) {
    return {};
  }
  float *input = api.designFftInput(fft);
  check(input != nullptr, "design FFT input must be available");
  if (input == nullptr) {
    api.designFftDestroy(fft);
    return {};
  }
  std::fill_n(input, fftSize, 0.0F);
  input[0] = 1.0F;
  check(api.designFftForward(fft) == ET_OK,
        "design FFT forward transform must succeed");
  const float *output = api.designFftOutput(fft);
  check(output != nullptr, "design FFT output must be available");
  auto spectrum = output == nullptr
                      ? std::vector<float>{}
                      : std::vector<float>(output, output + fftSize);
  check(std::ranges::all_of(spectrum, [](float value) {
          return std::isfinite(value);
        }),
        "design FFT output must be finite");
  api.designFftDestroy(fft);
  return spectrum;
}

static void checkCatalogsMatch(const BackendApi &scalar,
                               const BackendApi &simd) {
  const auto scalarCount = scalar.kernelCount();
  const auto simdCount = simd.kernelCount();
  check(scalarCount != 0u, "production backend catalog must not be empty");
  check(scalarCount == simdCount,
        "scalar and SIMD backend catalogs must have equal counts");
  for (auto index = std::uint32_t{0}; index < scalarCount && index < simdCount;
       ++index) {
    const auto scalarName = kernelName(scalar, index);
    check(!scalarName.empty(), "kernel name must be available");
    check(scalarName == kernelName(simd, index),
          "kernel names must match between variants");
    check(scalar.kernelParamsHash(index) == simd.kernelParamsHash(index),
          "kernel parameter hashes must match between variants");
    check(scalar.kernelParamBytesCapacity(index) ==
              simd.kernelParamBytesCapacity(index),
          "kernel parameter byte capacities must match between variants");
    for (auto slot = std::uint32_t{0}; slot < 4u; ++slot) {
      check(scalar.kernelAssetCapacity(index, slot) ==
                simd.kernelAssetCapacity(index, slot),
            "kernel asset capacities must match between variants");
    }
  }
}

static std::uint32_t findKernelIndex(const BackendApi &api,
                                     std::string_view typeName) {
  const auto count = api.kernelCount();
  for (auto index = std::uint32_t{0}; index < count; ++index) {
    if (kernelName(api, index) == typeName) {
      return index;
    }
  }
  return count;
}

static void checkEffeTuneCatalog(const BackendApi &api) {
  static constexpr std::array<std::string_view, 31> addedTypes = {
      "MultiChannelPanelPlugin",
      "ModeSwapPlugin", "SwingPlugin", "RoomTuningReverbPlugin", "SpeakerVirtualizerPlugin",
      "JustIntonationPlugin",
      "GroupDelayPEQPlugin", "MDSimulatorPlugin", "ClickRemoverPlugin",
      "ClipRestorerPlugin", "HumRemoverPlugin", "NoiseReductionPlugin",
      "CrosstalkCancellationPlugin", "NoteSpectrogramPlugin",
      "PitchMeterPlugin", "SpatialMapperPlugin", "TVAudioSimulatorPlugin",
      "AttackTonalBalancePlugin", "BassExtenderPlugin",
      "BassManagementPlugin", "ChromaSpiralPlugin", "TonalBalanceEQPlugin",
      "RhythmAnalyzerPlugin", "AnalogMeterPlugin",
      "AdaptivePredictionEffectPlugin", "SFZNotePlayerPlugin", "SoundFontPlayerPlugin",
      "NetworkReceivePlugin", "NetworkSendPlugin", "HeadphoneEQPlugin", "SpeakerDistortionCorrectionPlugin"};
  check(api.kernelCount() == 122u,
        "EffeTune 2.23 backend catalog must contain 122 kernels");
  for (const auto typeName : addedTypes) {
    check(findKernelIndex(api, typeName) < api.kernelCount(),
          "EffeTune 2.23 backend catalog must contain every required kernel");
  }
  struct Contract {
    std::string_view type;
    std::uint32_t hash;
    std::uint32_t floats;
    std::uint32_t assetBytes;
  };
  for (const auto &contract : std::array{
           Contract{"JustIntonationPlugin", 0x876d86d8u, 2u, 16u * 1024u * 1024u},
           Contract{"TonalBalanceEQPlugin", 0x0a5d8c64u, 36u, 0u},
           Contract{"ModeSwapPlugin", 0x32caacffu, 3u, 0u},
           Contract{"SwingPlugin", 0x378f6edau, 3u, 0u},
           Contract{"RoomTuningReverbPlugin", 0x96be6b1au, 7u, 33554432u},
           Contract{"SpeakerVirtualizerPlugin", 0x3d9c1632u, 4u, 33554432u},
           Contract{"MultiChannelPanelPlugin", 0xd3e936c3u, 95u, 0u},
           Contract{"RhythmAnalyzerPlugin", 0xf854c585u, 4u, 0u},
           Contract{"AnalogMeterPlugin", 0xad3d461cu, 7u, 0u},
           Contract{"AdaptivePredictionEffectPlugin", 0xebd8a6f0u, 10u, 0u},
           Contract{"SFZNotePlayerPlugin", 0x3785c6edu, 21u, 1073741824u},
           Contract{"NetworkReceivePlugin", 0x811c9dc5u, 0u, 0u},
           Contract{"NetworkSendPlugin", 0x811c9dc5u, 0u, 0u},
           Contract{"SoundFontPlayerPlugin", 0x98b0761bu, 15u, 1073741824u},
           Contract{"FifteenBandPEQPlugin", 0x5b2fb687u, 76u, 0u},
           Contract{"HeadphoneEQPlugin", 0xaf58b189u, 2u, 33554432u},
           Contract{"SpeakerDistortionCorrectionPlugin", 0x25d6dbd8u, 4u, 33554432u},
           Contract{"CassetteArtifactsPlugin", 0x328491aeu, 13u, 0u},
           Contract{"NoteSpectrogramPlugin", 0xb8518943u, 4u, 0u}}) {
    const auto index = findKernelIndex(api, contract.type);
    if (index >= api.kernelCount()) continue;
    const auto *definition = pipetune::findDspByTypeName(contract.type);
    check(api.kernelParamsHash(index) == contract.hash && definition != nullptr &&
              definition->floatCount == contract.floats &&
              api.kernelParamBytesCapacity(index) == 0u,
          "EffeTune 2.23 kernels must expose their official parameter layouts");
    for (auto slot = 0u; slot < 4u; ++slot)
      check(api.kernelAssetCapacity(index, slot) == (slot == 0u ? contract.assetBytes : 0u),
            "EffeTune 2.23 kernels must expose their official asset capacities");
  }
  const auto phaseSelectIndex = findKernelIndex(api, "PhaseSelectEqPlugin");
  check(phaseSelectIndex < api.kernelCount(),
        "EffeTune 2.12 backend catalog must retain Phase Select EQ");
  if (phaseSelectIndex < api.kernelCount()) {
    check(api.kernelParamsHash(phaseSelectIndex) == 0x51c6d77au,
          "EffeTune 2.12 Phase Select EQ must retain its parameter layout");
  }
  const auto tubeIndex = findKernelIndex(api, "TubeSimulatorPlugin");
  check(tubeIndex < api.kernelCount(),
        "EffeTune 2.12 backend catalog must retain Tube Simulator");
  if (tubeIndex < api.kernelCount()) {
    check(api.kernelParamsHash(tubeIndex) == 0x07986b4bu,
          "EffeTune 2.12 Tube Simulator must retain its parameter layout");
  }
}

static void checkCallerFloatingPointState(const BackendApi &api) {
#if defined(__i386__) || defined(__x86_64__)
  // Inspect MXCSR even when this i686 test driver was built without SSE flags.
  // The loaded native backend requires SSE2 independently of the driver ABI.
  const auto read = [] {
    auto value = std::uint32_t{};
    __asm__ volatile("stmxcsr %0" : "=m"(value));
    return value;
  };
  const auto write = [](std::uint32_t value) {
    __asm__ volatile("ldmxcsr %0" : : "m"(value));
  };
  const auto engine = api.engineCreate();
  check(engine != 0u && api.enginePrepare(engine, 48000, 2, 128, 4096) == ET_OK,
        "floating-point state test engine must prepare");
  const auto instance = api.instanceCreate(engine, "VolumePlugin");
  if (engine == 0u || instance == 0u) {
    check(false, "floating-point state test instance must be available");
    if (engine != 0u) api.engineDestroy(engine);
    return;
  }
  auto descriptor = std::array<std::uint8_t, 20>{1, 0, 0, 0, 1};
  for (auto byte = 0u; byte < 4u; ++byte)
    descriptor[8u + byte] = static_cast<std::uint8_t>(instance >> (byte * 8u));
  descriptor[12] = descriptor[16] = 1;
  descriptor[15] = 254;
  check(api.pipelineConfigure(engine, descriptor.data(), descriptor.size()) == ET_OK,
        "floating-point state test pipeline must configure");
  auto audio = std::array<float, 256>{};
  const auto original = read();
  for (auto rounding = 0u; rounding < 4u; ++rounding) {
    for (const auto flush : {0u, 0x40u, 0x8000u, 0x8040u}) {
      // Preserve rounding, both flush controls, and pre-existing sticky flags.
      // Mask exceptions so setting sticky flags cannot trap the test process.
      const auto expected = (original & ~0xe07fu) | 0x1f80u | (rounding << 13u) | flush | 0x21u;
      for (const auto pipeline : {false, true}) {
        for (const auto frames : {128u, 129u}) {
          std::fill(audio.begin(), audio.end(), std::bit_cast<float>(std::uint32_t{1}));
          std::fill_n(api.arenaCombinedPtr(engine), audio.size(), 0.25F);
          write(expected);
          const auto status = pipeline
              ? api.pipelineProcess(engine, 2, frames, 0.0, 0)
              : api.instanceProcess(engine, instance, audio.data(), 2, frames, 0.0);
          const auto observed = read();
          write(original);
          check(status == (frames == 128u ? ET_OK : ET_ERR_ARGS),
                "floating-point state check must cover successful and rejected renders");
          check(observed == expected,
                "native rendering must restore the caller's complete MXCSR on success and error");
        }
      }
    }
  }
  api.engineDestroy(engine);
#else
  static_cast<void>(api);
#endif
}

static void checkDecayAndQuietInput(const BackendApi &api) {
  for (const auto *type : {"ChorusPlugin", "FDNReverbPlugin"}) {
    const auto engine = api.engineCreate();
    check(engine != 0u && api.enginePrepare(engine, 48000, 2, 257, 0) == ET_OK,
          "decay test engine must prepare");
    const auto instance = api.instanceCreate(engine, type);
    const auto *definition = pipetune::findDspByTypeName(type);
    if (engine == 0u || instance == 0u || definition == nullptr) {
      check(false, "decay test instance must be available");
      if (engine != 0u) api.engineDestroy(engine);
      continue;
    }
    const auto fdn = std::string_view(type) == "FDNReverbPlugin";
    const auto *text = fdn ? R"({"rt":1.2,"wm":100,"dm":0})" : R"({"fb":75,"mx":100})";
    auto *document = yyjson_read(text, std::strlen(text), 0);
    const auto packed = pipetune::packDspParameters(*definition, yyjson_doc_get_root(document));
    yyjson_doc_free(document);
    check(api.instanceSetParams(engine, instance, packed.floats.data(), packed.floats.size(),
                                definition->hash, 0) == ET_OK,
          "wet decay parameters must apply");
    check(api.instanceLatency(engine, instance) == 0,
          "Chorus and FDN must not add algorithmic latency");
    auto first = std::vector<float>();
    auto block = std::array<float, 514>{};
    for (auto repeat = 0u; repeat < 2u; ++repeat) {
      check(api.instanceReset(engine, instance) == ET_OK, "decay reset must succeed");
      auto earlyEnergy = 0.0;
      auto finalPeak = 0.0F;
      for (auto offset = 0u; offset < 48000u * 12u; offset += 257u) {
        const auto frames = std::min(257u, 48000u * 12u - offset);
        // Very small input remains present after the impulse and its long tail.
        std::fill(block.begin(), block.end(), std::bit_cast<float>(std::uint32_t{1}));
        if (offset == 0) block[0] = block[frames] = 0.5F;
        check(api.instanceProcess(engine, instance, block.data(), 2, frames, offset / 48000.0) == ET_OK,
              "decay and subnormal input must process successfully");
        for (auto channel = 0u; channel < 2u; ++channel) {
          for (auto frame = 0u; frame < frames; ++frame) {
            const auto value = block[channel * frames + frame];
            check(std::isfinite(value), "long decay and subnormal input must remain finite");
            if (offset + frame < 48000u) {
              earlyEnergy += static_cast<double>(value) * value;
              if (repeat == 0u) first.push_back(value);
            }
            if (offset + frame >= 48000u * 11u) finalPeak = std::max(finalPeak, std::abs(value));
          }
        }
        if (repeat != 0u && offset < 48000u) {
          const auto start = static_cast<std::size_t>(offset) * 2u;
          const auto count = std::min(frames, 48000u - offset);
          for (auto channel = 0u; channel < 2u; ++channel)
            for (auto frame = 0u; frame < count; ++frame)
              check(std::abs(block[channel * frames + frame] - first[start + channel * count + frame]) < 1e-6F,
                    "reset must reproduce the audible decay");
        }
      }
      check(earlyEnergy > 1e-4 && finalPeak < 1e-8F,
            "a wet impulse must sound and decay to silence despite subnormal input");
    }
    api.engineDestroy(engine);
  }
}

static void checkUnrelatedInstanceDestruction(const BackendApi &api) {
  const auto engine = api.engineCreate();
  check(engine != 0u && api.enginePrepare(engine, 48000, 2, 128, 4096) == ET_OK,
        "destruction test engine must prepare");
  const auto member = api.instanceCreate(engine, "AttackTonalBalancePlugin");
  const auto unrelated = api.instanceCreate(engine, "VolumePlugin");
  const auto *definition = pipetune::findDspByTypeName("AttackTonalBalancePlugin");
  if (engine == 0u || member == 0u || unrelated == 0u || definition == nullptr) {
    check(false, "destruction test instances must be available");
    if (engine != 0u) api.engineDestroy(engine);
    return;
  }
  const auto packed = pipetune::packDspParameters(*definition, nullptr);
  check(api.instanceSetParams(engine, member, packed.floats.data(),
                              static_cast<std::uint32_t>(packed.floats.size()), definition->hash, 0) == ET_OK,
        "neutral delayed DSP parameters must apply");
  // Version 1, one enabled node, main bus in/out, all channels, enabled section.
  auto descriptor = std::array<std::uint8_t, 20>{1, 0, 0, 0, 1};
  for (auto byte = 0u; byte < 4u; ++byte)
    descriptor[8u + byte] = static_cast<std::uint8_t>(member >> (byte * 8u));
  descriptor[12] = 1;
  descriptor[15] = 254;
  descriptor[16] = 1;
  check(api.pipelineConfigure(engine, descriptor.data(), descriptor.size()) == ET_OK &&
            api.pipelineLatency(engine) == 5120u, "delayed pipeline must configure");
  auto *audio = api.arenaCombinedPtr(engine);
  if (audio == nullptr) {
    check(false, "pipeline arena must be available");
    api.engineDestroy(engine);
    return;
  }
  for (auto block = 0u; block < 43u; ++block) {
    std::fill_n(audio, 256u, 0.0F);
    if (block == 0u) audio[0] = audio[128] = 0.25F;
    if (block == 1u) api.instanceDestroy(engine, unrelated);
    check(api.pipelineLatency(engine) == 5120u &&
              api.pipelineProcess(engine, 2, 128, block * 128 / 48000.0, 0) == ET_OK,
          "destroying an unrelated instance must preserve pipeline latency and execution");
    for (auto ch = 0u; ch < 2u; ++ch)
      for (auto i = 0u; i < 128u; ++i)
        check(std::abs(audio[ch * 128u + i] - (block * 128u + i == 5120u ? 0.25F : 0.0F)) < 2e-5F,
              "unrelated destruction must retain pending delayed PCM");
  }
  api.instanceDestroy(engine, member);
  check(api.pipelineLatency(engine) == 0u &&
            api.pipelineProcess(engine, 2, 128, 1.0, 0) == ET_ERR_STATE,
        "destroying a pipeline member must invalidate the pipeline");
  api.engineDestroy(engine);
}

static void checkTubeRuntimeContract(const BackendApi &api) {
  constexpr auto telemetryBytes = std::uint32_t{64u * 1024u};
  const auto engine = api.engineCreate();
  check(engine != 0u, "Tube Simulator test engine must be created");
  if (engine == 0u) {
    return;
  }

  auto instance = et_instance{0};
  const auto prepared =
      api.enginePrepare(engine, 48000.0F, 2u, 64u, telemetryBytes);
  check(prepared == ET_OK, "Tube Simulator test engine must be prepared");
  if (prepared == ET_OK) {
    instance = api.instanceCreate(engine, "TubeSimulatorPlugin");
    check(instance != 0u, "Tube Simulator instance must be created");
  }
  if (instance != 0u) {
    check(api.instanceLatency(engine, instance) == 64u,
          "Tube Simulator must expose its 64-frame latency");
    auto event = et_runtime_event_state{};
    check(api.instanceRuntimeEvent(engine, instance, &event) == ET_OK,
          "Tube Simulator runtime event must be readable");
    check(event.generation == 0u && event.latched == 0u && event.cause == 0u,
          "Tube Simulator must start without a latched runtime event");

    auto faultInput = std::array{
        std::numeric_limits<float>::quiet_NaN(), 0.0F};
    check(api.instanceProcess(engine, instance, faultInput.data(), 2u, 1u,
                              0.0) == ET_OK,
          "Tube Simulator must recover from non-finite input");
    check(std::ranges::all_of(faultInput, [](float value) {
            return std::isfinite(value);
          }),
          "Tube Simulator safety recovery must emit finite audio");
    check(api.instanceRuntimeEvent(engine, instance, &event) == ET_OK,
          "Tube Simulator safety runtime event must be readable");
    check(event.generation == 1u && event.latched == 1u && event.cause == 2u,
          "Tube Simulator must publish its processing-safety runtime event");
    api.instanceDestroy(engine, instance);
  }
  api.engineDestroy(engine);
}

struct GoldenEvent {
  std::uint32_t frame;
  std::vector<float> parameters;
};

struct GoldenCase {
  const char *name;
  const char *typeName;
  float sampleRate;
  std::uint32_t frameCount;
  std::uint32_t channelCount;
  std::uint32_t blockSize;
  std::uint64_t seed;
  std::span<const float> parameters;
  float tolerance;
  std::vector<float> expected;
  std::string_view stimulus = "noise";
  std::vector<GoldenEvent> events = {};
  yyjson_val *asset = nullptr;
};

static std::vector<float> readGoldenAudio(const std::filesystem::path &path,
                                          const char *name) {
  auto input = std::ifstream(path, std::ios::binary | std::ios::ate);
  if (!input) {
    std::fprintf(stderr, "EffeTune backend artifact check failed: %s golden "
                         "output must be readable\n",
                 name);
    ++failures;
    return {};
  }
  const auto byteCount = input.tellg();
  if (byteCount <= 0 || byteCount % static_cast<std::streamoff>(sizeof(float)) !=
                            std::streamoff{0}) {
    std::fprintf(stderr, "EffeTune backend artifact check failed: %s golden "
                         "output must contain float32 samples\n",
                 name);
    ++failures;
    return {};
  }
  auto audio = std::vector<float>(
      static_cast<std::size_t>(byteCount) / sizeof(float));
  input.seekg(0, std::ios::beg);
  input.read(reinterpret_cast<char *>(audio.data()),
             static_cast<std::streamsize>(byteCount));
  if (!input) {
    std::fprintf(stderr, "EffeTune backend artifact check failed: %s golden "
                         "output must be read completely\n",
                 name);
    ++failures;
    return {};
  }
  return audio;
}

static std::vector<float> seededNoiseInput(std::uint32_t frameCount,
                                           std::uint32_t channelCount,
                                           std::uint64_t seed) {
  constexpr auto float53Denominator = 9007199254740992.0;
  auto state = seed;
  auto input = std::vector<float>(
      static_cast<std::size_t>(frameCount) * channelCount);
  for (auto &sample : input) {
    auto value = state;
    value ^= value << 13u;
    value ^= value >> 7u;
    value ^= value << 17u;
    state = value;
    const auto uniform =
        static_cast<double>(value >> 11u) / float53Denominator;
    sample = static_cast<float>(uniform * 2.0 - 1.0);
  }
  return input;
}

static std::vector<float> goldenInput(const GoldenCase &testCase) {
  if (testCase.stimulus == "noise")
    return seededNoiseInput(testCase.frameCount, testCase.channelCount, testCase.seed);
  auto audio = std::vector<float>(std::size_t{testCase.frameCount} * testCase.channelCount, 0.0F);
  if (testCase.stimulus == "swingBeat") {
    // Reproduce the 120 BPM pattern in EffeTune tools/dsp-parity/stimuli.mjs.
    auto seed = 0x1234567u;
    const auto noise = [&] {
      seed = seed * 1664525u + 1013904223u;
      return seed / 2147483648.0 - 1.0;
    };
    const double rate = testCase.sampleRate;
    for (auto beat = 0u; ; ++beat) {
      const auto start = static_cast<std::size_t>(std::round(beat * 0.25 * rate));
      if (start >= testCase.frameCount) break;
      const auto add = [&](double duration, auto voice) {
        const auto count = std::min(testCase.frameCount - start, static_cast<std::size_t>(std::round(duration * rate)));
        for (auto i = std::size_t{}; i < count; ++i)
          audio[start + i] = static_cast<float>(audio[start + i] + voice(i / rate));
      };
      add(0.04, [&](double t) { return 0.12 * noise() * std::exp(-t / 0.012); });
      if (beat % 2 != 0) continue;
      add(0.3, [](double t) {
        return 0.7 * std::sin(2 * std::numbers::pi * (50 * t + 1.8 * (1 - std::exp(-t / 0.03)))) * std::exp(-t / 0.12);
      });
      if (beat % 4 == 2) add(0.2, [&](double t) { return 0.35 * noise() * std::exp(-t / 0.05); });
    }
    for (auto i = 0u; i < testCase.frameCount; ++i)
      audio[i] += static_cast<float>(0.01 * ((i % 240) / 120.0 - 1));
    for (auto ch = std::size_t{1}; ch < testCase.channelCount; ++ch)
      std::copy_n(audio.data(), testCase.frameCount, audio.data() + ch * testCase.frameCount);
    return audio;
  }
  for (auto ch = std::size_t{0}; ch < testCase.channelCount; ++ch) {
    for (auto frame = 0u; frame < testCase.frameCount; ++frame) {
      auto value = 0.0;
      if (testCase.stimulus == "imp") {
        value = frame == 0u || frame == 1000u + ch ? 1.0 : 0.0;
      } else if (testCase.stimulus == "sin1k") {
        value = std::sin(2.0 * std::numbers::pi * 1000.0 * frame / testCase.sampleRate) * std::pow(10.0, -6.0 / 20.0);
      } else if (testCase.stimulus == "sweep") {
        const auto rate = std::log(std::min(20000.0, testCase.sampleRate * 0.45) / 20.0) /
            (testCase.frameCount / static_cast<double>(testCase.sampleRate));
        value = std::sin(2.0 * std::numbers::pi * 20.0 *
            std::expm1(rate * frame / testCase.sampleRate) / rate) * std::pow(10.0, -12.0 / 20.0);
      } else if (testCase.stimulus == "sq50") {
        // Match the reference's binary64 operation boundaries. Extended x87
        // intermediates can change the sign at a square-wave zero crossing.
        volatile double phase = 2.0 * std::numbers::pi * 50.0;
        phase = phase * frame;
        phase = phase / testCase.sampleRate;
        value = std::sin(phase) >= 0.0 ?
            std::pow(10.0, -3.0 / 20.0) : -std::pow(10.0, -3.0 / 20.0);
      } else if (testCase.stimulus == "fs") {
        value = ((frame + ch) & 1u) == 0u ? 1.0 : -1.0;
      } else if (testCase.stimulus == "step") {
        value = frame < testCase.frameCount / 2u ? 0.0 : 0.5;
      } else if (testCase.stimulus == "silence") {
        value = 0.0;
      } else {
        check(false, "golden stimulus must be implemented");
        return {};
      }
      audio[ch * testCase.frameCount + frame] = static_cast<float>(value);
    }
  }
  return audio;
}

static bool activateGoldenAsset(const BackendApi &api, et_engine engine, et_instance instance,
    const GoldenCase &testCase, const pipetune_effetune_asset_info_v1 &info,
    std::span<const std::uint8_t> bytes, std::uint32_t slot, std::uint32_t format) {
  if (api.instanceAssetCopy(engine, instance, slot, &info, bytes.data(), bytes.size(), format) != ET_OK) return false;
  const auto frames = std::max(32u, testCase.blockSize);
  auto silence = std::vector<float>(std::size_t{testCase.channelCount} * frames, 0.0F);
  auto assetState = api.instanceAssetState(engine, instance, slot) & 0xffu;
  for (auto calls = 0u; assetState == ET_ASSET_STATE_PREPARING && calls < 100000u; ++calls) {
    std::fill(silence.begin(), silence.end(), 0.0F);
    if (api.instanceProcess(engine, instance, silence.data(), testCase.channelCount, frames, 0.0) != ET_OK) return false;
    assetState = api.instanceAssetState(engine, instance, slot) & 0xffu;
  }
  return assetState == ET_ASSET_STATE_ACTIVE && api.instanceReset(engine, instance) == ET_OK;
}

// Match tools/dsp-parity/runners.mjs and the native parity runner's preparation:
// synthetic sparse IR or quantized SFZ sine, ACTIVE, then reset before the signal.
static bool prepareGoldenAsset(const BackendApi &api, et_engine engine,
                                et_instance instance, const GoldenCase &testCase) {
  auto *asset = testCase.asset;
  if (!yyjson_is_obj(asset)) return true;
  const auto integer = [](yyjson_val *object, const char *key) {
    return static_cast<std::uint32_t>(yyjson_get_uint(yyjson_obj_get(object, key)));
  };
  if (auto *sfz = yyjson_obj_get(asset, "sfz"); yyjson_is_obj(sfz)) {
    const auto *kind = yyjson_get_str(yyjson_obj_get(sfz, "kind"));
    if (kind == nullptr || std::string_view(kind) != "sfz-sine-v1") return false;
    auto sample = pipetune::assets::SfzSample{"synthetic-sine", {48000, {std::vector<float>(4096)}}};
    for (auto frame = 0u; frame < 4096; ++frame) {
      const auto value = std::sin(2 * std::numbers::pi * 1000 * frame / 48000.0) * 0.2 * 32768;
      sample.audio.channels.front()[frame] = static_cast<float>(std::floor(value + 0.5) / 32768);
    }
    auto region = pipetune::assets::SfzRegion{};
    region.sample = sample.path;
    region.pitch_keycenter = 83;
    region.amp_veltrack = 0;
    region.end = 4095;
    region.loop_mode = 2;
    region.loop_end = 4095;
    const auto bank = pipetune::assets::packSfzBank(std::span(&region, 1), std::span(&sample, 1),
        pipetune::assets::kMaximumSfzBytes);
    auto additionalBytes = std::uint64_t{0};
    const auto controlBytes = 32u + 4u * (12u + 113u * bank.regionCount);
    const auto playerKind = std::string_view(testCase.typeName) == "SoundFontPlayerPlugin"
        ? ET_SAMPLE_PLAYER_MAIN : ET_SAMPLE_PLAYER_NOTE;
    if (api.samplePlayerPreparationBytes(bank.payload.data(), controlBytes, bank.payload.size(),
        ET_ASSET_F32_MULTICH, testCase.sampleRate, testCase.channelCount,
        std::max(32u, testCase.blockSize), 0, &additionalBytes, playerKind) != ET_OK ||
        additionalBytes + bank.payload.size() > UINT32_MAX) return false;
    const auto info = pipetune_effetune_asset_info_v1{.channels = 1, .frames = bank.samples,
        .topology = 0, .head_block = 0, .rate_divider = 1, .path_count = 0, .input_count = 0,
        .processing_channels = testCase.channelCount,
        .footprint_bytes = static_cast<std::uint32_t>(bank.payload.size() + additionalBytes),
        .byte_size = static_cast<std::uint32_t>(bank.payload.size())};
    return activateGoldenAsset(api, engine, instance, testCase, info, bank.payload, 0, ET_ASSET_F32_MULTICH);
  }
  auto *ir = yyjson_obj_get(asset, "ir");
  const auto *kind = yyjson_get_str(yyjson_obj_get(ir, "kind"));
  if (kind == nullptr || std::string_view(kind) != "sparse-decay-v1") return false;
  auto info = pipetune_effetune_asset_info_v1{
      .channels = integer(asset, "channels"), .frames = integer(asset, "frames"),
      .topology = integer(asset, "topology"), .head_block = integer(asset, "headBlock"),
      .rate_divider = integer(asset, "rateDivider"), .path_count = integer(asset, "pathCount"),
      .input_count = integer(asset, "inputCount"), .processing_channels = testCase.channelCount,
      .footprint_bytes = 32u * 1024u * 1024u, .byte_size = 0u};
  auto samples = std::vector<float>(std::size_t{info.channels} * info.frames, 0.0F);
  auto state = integer(ir, "seed");
  if (state == 0u) state = 0x49525631u;
  const auto next = [&state]() { state = state * 1664525u + 1013904223u; return state; };
  const auto number = [ir](const char *key, double fallback) {
    auto *value = yyjson_obj_get(ir, key);
    return yyjson_is_num(value) ? yyjson_get_num(value) : fallback;
  };
  const auto direct = number("directGain", 0.7);
  const auto tail = number("tailGain", 0.45);
  const auto tapCount = static_cast<std::uint32_t>(number("tapCount", 17));
  for (auto channel = std::size_t{0}; channel < info.channels; ++channel) {
    const auto gain = 1.0 - channel * 0.12;
    samples[channel * info.frames] = static_cast<float>(direct * gain);
    for (auto tap = 1u; tap < tapCount; ++tap) {
      const auto frame = 1u + next() % std::max(1u, info.frames - 1u);
      const auto sign = (next() & 1u) == 0u ? 1.0 : -1.0;
      auto &sample = samples[channel * info.frames + frame];
      sample = static_cast<float>(sample + sign * tail * gain *
          std::exp(-4.0 * frame / info.frames) / std::sqrt(tap + 1.0));
    }
    if (info.frames > 1u) {
      auto &last = samples[(channel + 1u) * info.frames - 1u];
      last = static_cast<float>(last + tail * gain * 0.01);
    }
  }
  auto bytes = std::vector<std::uint8_t>(32u + info.path_count * 12u + samples.size() * 4u, 0u);
  const auto write = [&bytes](std::size_t offset, std::uint32_t value) {
    for (auto i = 0u; i < 4u; ++i) bytes[offset + i] = static_cast<std::uint8_t>(value >> (8u * i));
  };
  write(0, 0x31415445u); write(4, info.channels); write(8, info.frames);
  write(12, static_cast<std::uint32_t>(std::round(testCase.sampleRate / info.rate_divider)));
  write(16, info.topology); write(20, info.path_count);
  auto offset = std::size_t{32u};
  for (auto index = 0u; index < info.path_count; ++index) {
    auto *path = yyjson_arr_get(yyjson_obj_get(asset, "paths"), index);
    write(offset, integer(path, "input")); write(offset + 4u, integer(path, "output"));
    write(offset + 8u, integer(path, "irChannel")); offset += 12u;
  }
  for (const auto sample : samples) { write(offset, std::bit_cast<std::uint32_t>(sample)); offset += 4u; }
  info.byte_size = static_cast<std::uint32_t>(bytes.size());
  return activateGoldenAsset(api, engine, instance, testCase, info, bytes, integer(asset, "slot"), integer(asset, "format"));
}

static std::vector<float> renderGoldenCase(const BackendApi &api,
                                           const GoldenCase &testCase) {
  constexpr auto telemetryBytes = std::uint32_t{64u * 1024u};
  const auto kernelIndex = findKernelIndex(api, testCase.typeName);
  if (kernelIndex >= api.kernelCount()) {
    std::fprintf(stderr, "EffeTune backend artifact check failed: %s kernel "
                         "must be available\n",
                 testCase.name);
    ++failures;
    return {};
  }

  const auto engine = api.engineCreate();
  if (engine == 0u) {
    std::fprintf(stderr, "EffeTune backend artifact check failed: %s test "
                         "engine must be created\n",
                 testCase.name);
    ++failures;
    return {};
  }
  auto audio = std::vector<float>{};
  auto instance = et_instance{0};
  const auto prepared = api.enginePrepare(
      engine, testCase.sampleRate, testCase.channelCount,
      std::max(testCase.blockSize, std::uint32_t{32}),
      telemetryBytes);
  if (prepared != ET_OK) {
    std::fprintf(stderr, "EffeTune backend artifact check failed: %s test "
                         "engine must be prepared\n",
                 testCase.name);
    ++failures;
  }
  if (prepared == ET_OK) {
    instance = api.instanceCreate(engine, testCase.typeName);
    if (instance == 0u) {
      std::fprintf(stderr, "EffeTune backend artifact check failed: %s "
                           "instance must be created\n",
                   testCase.name);
      ++failures;
    }
  }
  if (instance != 0u) {
    const auto seeded = api.instanceSetSeed(
        engine, instance, static_cast<std::uint32_t>(testCase.seed),
        static_cast<std::uint32_t>(testCase.seed >> 32u));
    const auto staged = api.instanceSetParams(
        engine, instance, testCase.parameters.data(),
        static_cast<std::uint32_t>(testCase.parameters.size()),
        api.kernelParamsHash(kernelIndex), 0u);
    if (seeded != ET_OK || staged != ET_OK) {
      std::fprintf(stderr, "EffeTune backend artifact check failed: %s "
                           "instance must accept its seed and parameters\n",
                   testCase.name);
      ++failures;
    }
    if (seeded == ET_OK && staged == ET_OK) {
      if (std::string_view(testCase.typeName) == "TubeSimulatorPlugin")
        check(api.instanceReset(engine, instance) == ET_OK, "reset must retain pending Tube Simulator settings");
      const auto assetReady = prepareGoldenAsset(api, engine, instance, testCase);
      check(assetReady, "golden asset must copy, become ACTIVE and reset before processing");
      if (!assetReady) { api.instanceDestroy(engine, instance); api.engineDestroy(engine); return {}; }
      const auto input = goldenInput(testCase);
      if (input.size() != testCase.expected.size()) {
        api.instanceDestroy(engine, instance);
        api.engineDestroy(engine);
        return {};
      }
      auto eventIndex = std::size_t{0};
      audio = input;
      auto block = std::vector<float>(
          static_cast<std::size_t>(testCase.channelCount) *
          testCase.blockSize);
      for (auto startFrame = std::uint32_t{0};
           startFrame < testCase.frameCount;) {
        while (eventIndex < testCase.events.size() && testCase.events[eventIndex].frame == startFrame) {
          const auto &parameters = testCase.events[eventIndex++].parameters;
          check(api.instanceSetParams(engine, instance, parameters.data(),
                    static_cast<std::uint32_t>(parameters.size()), api.kernelParamsHash(kernelIndex), 0u) == ET_OK,
                "golden parameter events must be accepted at their frame boundary");
        }
        const auto nextEvent = eventIndex < testCase.events.size() ? testCase.events[eventIndex].frame : testCase.frameCount;
        const auto blockFrames = std::min(testCase.blockSize, nextEvent - startFrame);
        for (auto channel = std::uint32_t{0};
             channel < testCase.channelCount;
             ++channel) {
          const auto sourceOffset =
              static_cast<std::size_t>(channel) * testCase.frameCount +
              startFrame;
          const auto blockOffset =
              static_cast<std::size_t>(channel) * blockFrames;
          std::copy_n(input.data() + sourceOffset, blockFrames,
                      block.data() + blockOffset);
        }
        const auto processed = api.instanceProcess(
            engine, instance, block.data(), testCase.channelCount, blockFrames,
            static_cast<double>(startFrame) / testCase.sampleRate);
        if (processed != ET_OK) {
          std::fprintf(stderr, "EffeTune backend artifact check failed: %s "
                               "instance must process every block\n",
                       testCase.name);
          ++failures;
          audio.clear();
          break;
        }
        for (auto channel = std::uint32_t{0};
             channel < testCase.channelCount;
             ++channel) {
          const auto targetOffset =
              static_cast<std::size_t>(channel) * testCase.frameCount +
              startFrame;
          const auto blockOffset =
              static_cast<std::size_t>(channel) * blockFrames;
          std::copy_n(block.data() + blockOffset, blockFrames,
                      audio.data() + targetOffset);
        }
        startFrame += blockFrames;
      }
    }
    api.instanceDestroy(engine, instance);
  }
  api.engineDestroy(engine);
  if (!std::ranges::all_of(audio,
                           [](float value) { return std::isfinite(value); })) {
    std::fprintf(stderr, "EffeTune backend artifact check failed: %s output "
                         "must remain finite\n",
                 testCase.name);
    ++failures;
  }
  return audio;
}

static void checkSfzPreviewTransitions(const BackendApi &api) {
  const auto *definition = pipetune::findDspByTypeName("SFZNotePlayerPlugin");
  check(definition != nullptr, "SFZ preview catalog must be available");
  if (definition == nullptr) return;
  const auto pack = [definition](int midi, int velocity) {
    const auto text = "{\"dm\":0,\"wm\":100,\"pm\":" + std::to_string(midi) +
        ",\"pv\":" + std::to_string(velocity) + "}";
    auto *document = yyjson_read(text.data(), text.size(), 0);
    auto result = pipetune::packDspParameters(*definition, yyjson_doc_get_root(document));
    yyjson_doc_free(document);
    check(result.error.empty(), "SFZ preview events must pack");
    return result.floats;
  };
  const auto initial = pack(-1, 100);
  auto testCase = GoldenCase{"SFZ preview transitions", "SFZNotePlayerPlugin", 48000,
      10240, 2, 128, 0xeffe7a5eu, initial, 0, std::vector<float>(20480)};
  testCase.stimulus = "silence";
  testCase.events = {{2048, pack(83, 1)}, {4096, pack(-1, 1)},
      {6144, pack(83, 127)}, {8192, pack(-1, 127)}};
  constexpr auto asset = std::string_view(R"json({"sfz":{"kind":"sfz-sine-v1"}})json");
  auto *document = yyjson_read(asset.data(), asset.size(), 0);
  testCase.asset = yyjson_doc_get_root(document);
  const auto audio = renderGoldenCase(api, testCase);
  yyjson_doc_free(document);
  check(audio.size() == 20480, "SFZ preview must process every event block");
  if (audio.size() != 20480) return;
  for (auto channel = 0u; channel < 2; ++channel) {
    const auto samples = std::span(audio).subspan(channel * 10240, 10240);
    const auto silent = [&](std::size_t start, std::size_t count) {
      return std::ranges::all_of(samples.subspan(start, count), [](float value) { return value == 0; });
    };
    check(silent(0, 2048), "default SFZ parameters must not preview without a note");
    check(silent(4608, 1536) && silent(8704, 1536),
        "releasing preview must stop the voice on silent input");
    auto energy = 0.0;
    for (auto frame = 2560u; frame < 4096; ++frame) {
      energy += double{samples[frame]} * samples[frame];
      // The fixture disables velocity tracking; both endpoint velocities must
      // restart the same prepared sample after the previous voice has stopped.
      check(std::abs(samples[frame] - samples[frame + 4096]) < 1e-7F,
          "SFZ preview must restart deterministically at both velocity endpoints");
    }
    check(energy / 1536 > 0.01, "explicit SFZ preview must sound without detected input");
  }
}

static void checkGoldenCase(const BackendApi &api, std::uint32_t variant,
                            const GoldenCase &testCase) {
  if (const auto *type = std::getenv("PIPETUNE_GOLDEN_TYPE"); type != nullptr &&
      std::string_view(type) != testCase.typeName) return;
  const auto actual = renderGoldenCase(api, testCase);
  if (actual.size() != testCase.expected.size()) {
    std::fprintf(stderr, "EffeTune backend artifact check failed: %s output "
                         "size must match the official golden\n",
                 testCase.name);
    ++failures;
    return;
  }
  auto maximumDifference = 0.0F;
  auto maximumIndex = std::size_t{0};
  for (auto index = std::size_t{0}; index < actual.size(); ++index) {
    const auto difference = std::abs(actual[index] - testCase.expected[index]);
    if (difference > maximumDifference) {
      maximumDifference = difference;
      maximumIndex = index;
    }
  }
  if (maximumDifference > testCase.tolerance) {
    std::fprintf(stderr,
                 "EffeTune backend variant %u differs from the official "
                 "%s golden at sample %zu: %.9g > %.9g\n",
                 variant, testCase.name, maximumIndex,
                 static_cast<double>(maximumDifference),
                 static_cast<double>(testCase.tolerance));
    ++failures;
  }
  std::printf("variant=%u type=%s case=%s max_abs=%.9g tolerance=%.9g\n",
              variant, testCase.typeName, testCase.name,
              static_cast<double>(maximumDifference), static_cast<double>(testCase.tolerance));
}

static void checkMetadataGoldens(const BackendApi &api, std::uint32_t variant,
                                  const std::filesystem::path &directory,
                                  std::uint32_t caseCount, std::uint32_t firstCase = 1u) {
  for (auto number = firstCase; number < firstCase + caseCount; ++number) {
    auto filename = std::array<char, 32>{};
    std::snprintf(filename.data(), filename.size(), "case-%03u.json", number);
    const auto path = directory / filename.data();
    auto *document = yyjson_read_file(path.c_str(), 0, nullptr, nullptr);
    check(document != nullptr, "official golden metadata must load");
    if (document == nullptr) continue;
    auto *root = yyjson_doc_get_root(document);
    const auto *type = yyjson_get_str(yyjson_obj_get(root, "type"));
    const auto *definition = pipetune::findDspByTypeName(type);
    check(definition != nullptr, "golden DSP must exist in the native catalog");
    if (definition == nullptr) {
      yyjson_doc_free(document);
      continue;
    }
    auto parameters = pipetune::packDspParameters(*definition, yyjson_obj_get(root, "params"));
    check(parameters.error.empty(), "golden parameters must pack");
    // The official parity runner canonicalizes crossover controls and carries
    // the canonical values between events, separately from the JSON packer.
    const auto canonicalize = [type](auto &values) {
      if (std::string_view(type) == "MultibandSaturationPlugin")
        values[1] = std::max(values[0], values[1]);
    };
    canonicalize(parameters.floats);
    const auto integer = [root](const char *key) {
      return static_cast<std::uint32_t>(yyjson_get_uint(yyjson_obj_get(root, key)));
    };
    auto testCase = GoldenCase{
        yyjson_get_str(yyjson_obj_get(root, "id")), type,
        static_cast<float>(integer("sampleRate")), integer("frameCount"),
        integer("channels"), integer("blockSize"),
        std::stoull(yyjson_get_str(yyjson_obj_get(root, "seed")), nullptr, 0),
        parameters.floats,
        static_cast<float>(yyjson_get_num(yyjson_obj_get(yyjson_obj_get(root, "tolerance"), "abs"))),
        readGoldenAudio(directory / yyjson_get_str(yyjson_obj_get(root, "binary")), type)};
    testCase.asset = yyjson_obj_get(root, "asset");
    testCase.stimulus = yyjson_get_str(yyjson_obj_get(root, "stimulus"));
    auto staged = parameters.floats;
    auto *events = yyjson_obj_get(root, "events");
    for (auto i = std::size_t{0}; i < yyjson_arr_size(events); ++i) {
      auto *event = yyjson_arr_get(events, i);
      auto *changes = yyjson_obj_get(event, "params");
      const auto packed = pipetune::packDspParameters(*definition, changes);
      check(packed.error.empty(), "golden parameter event must pack");
      for (auto field = std::size_t{0}; field < definition->elements.size(); ++field) {
        const auto &element = definition->elements[field];
        const auto key = !element.objectArrayKey.empty() ? element.objectArrayKey :
                         !element.arrayKey.empty() ? element.arrayKey : element.directKey;
        if (yyjson_obj_getn(changes, key.data(), key.size()) != nullptr)
          staged[field] = packed.floats[field];
      }
      canonicalize(staged);
      testCase.events.push_back({
          static_cast<std::uint32_t>(yyjson_get_uint(yyjson_obj_get(event, "frame"))), staged});
    }
    checkGoldenCase(api, variant, testCase);
    yyjson_doc_free(document);
  }
}

static void checkGoldenCases(const BackendApi &api, std::uint32_t variant,
                             std::span<const GoldenCase> testCases) {
  for (const auto &testCase : testCases) {
    checkGoldenCase(api, variant, testCase);
  }
}

static void checkSharedGoldens(const BackendApi &api, std::uint32_t variant,
                                    const std::filesystem::path &pluginRoot) {
  checkMetadataGoldens(api, variant, pluginRoot / "modulation/mode_swap/golden", 7u);
  checkMetadataGoldens(api, variant, pluginRoot / "modulation/swing/golden", 3u);
  checkMetadataGoldens(api, variant, pluginRoot / "reverb/room_tuning_reverb/golden", 2u);
  checkMetadataGoldens(api, variant, pluginRoot / "spatial/speaker_virtualizer/golden", 5u);
  checkMetadataGoldens(api, variant, pluginRoot / "modulation/just_intonation/golden", 3u);
  checkMetadataGoldens(api, variant, pluginRoot / "basics/multi_channel_panel/golden", 7u);
  for (const auto *path : {"basics/fir_crossover", "eq/five_band_fir_peq", "eq/group_delay_eq",
                           "eq/group_delay_peq", "eq/room_eq"})
    checkMetadataGoldens(api, variant, pluginRoot / path / "golden", 1u);
  checkMetadataGoldens(api, variant, pluginRoot / "spatial/crosstalk_cancellation/golden", 1u, 6u);
}

static void checkAllAbiSymbols(void *handle) {
  static constexpr std::array names = {
      "et_abi_version",
      "et_build_flags",
      "pipetune_effetune_backend_variant",
      "pipetune_effetune_live_api_v1",
      "pipetune_effetune_instance_asset_copy_v1",
      "et_kernel_count",
      "et_kernel_name",
      "et_kernel_params_hash",
      "et_kernel_param_bytes_capacity",
      "et_kernel_asset_capacity",
      "et_design_fft_create",
      "et_design_fft_destroy",
      "et_design_fft_input",
      "et_design_fft_output",
      "et_design_fft_forward",
      "et_design_fft_inverse",
      "et_engine_memory_required",
      "et_engine_create",
      "et_engine_destroy",
      "et_engine_prepare",
      "et_engine_reset",
      "et_engine_set_telemetry_rate",
      "et_instance_create",
      "et_instance_destroy",
      "et_instance_reset",
      "et_instance_latency",
      "et_instance_set_tap",
      "et_instance_set_seed",
      "et_instance_set_params",
      "et_instance_set_param_bytes",
      "et_sample_player_preparation_bytes",
      "et_instance_asset_state",
      "et_instance_process",
      "et_instance_runtime_event",
      "et_arena_combined_ptr",
      "et_arena_bus_ptr",
      "et_arena_scratch_ptr",
      "et_scratch_ptr",
      "et_telemetry_staging_ptr",
      "et_telemetry_capacity",
      "et_telemetry_read",
      "et_pipeline_configure",
      "et_pipeline_latency",
      "et_pipeline_process"};
  for (const char *name : names) {
    dlerror();
    void *address = dlsym(handle, name);
    check(dlerror() == nullptr && address != nullptr,
          "every required backend ABI symbol must be exported");
  }

  dlerror();
  void *legacyVariant = dlsym(handle, "et_backend_variant");
  const char *legacyVariantError = dlerror();
  check(legacyVariantError != nullptr && legacyVariant == nullptr,
        "the backend must not extend the official EffeTune ABI");
}

static std::uint32_t expectedVariant(const std::filesystem::path &path) {
  const auto filename = path.filename().string();
  if (filename == "libeffetune-dsp-scalar.so") {
    return PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR;
  }
  if (filename == "libeffetune-dsp-simd.so") {
    return PIPETUNE_EFFETUNE_BACKEND_VARIANT_SIMD_BASELINE;
  }
  if (filename == "libeffetune-dsp-simd-x86-64-v3.so") {
    return PIPETUNE_EFFETUNE_BACKEND_VARIANT_X86_64_V3;
  }
  if (filename == "libeffetune-dsp-simd-x86-64-v4.so") {
    return PIPETUNE_EFFETUNE_BACKEND_VARIANT_X86_64_V4;
  }
  if (filename == "libeffetune-dsp-simd-arm64-sve.so") {
    return PIPETUNE_EFFETUNE_BACKEND_VARIANT_ARM64_SVE;
  }
  check(false, "backend filename must identify a supported variant");
  return PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR;
}

static bool cpuSupports(std::uint32_t variant) {
  if (variant == PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR ||
      variant == PIPETUNE_EFFETUNE_BACKEND_VARIANT_SIMD_BASELINE) {
    return true;
  }
  if (variant == PIPETUNE_EFFETUNE_BACKEND_VARIANT_X86_64_V3) {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_cpu_init();
    return __builtin_cpu_supports("x86-64-v3") != 0;
#else
    return false;
#endif
  }
  if (variant == PIPETUNE_EFFETUNE_BACKEND_VARIANT_X86_64_V4) {
#if defined(__x86_64__)
    __builtin_cpu_init();
    return __builtin_cpu_supports("x86-64-v4") != 0;
#else
    return false;
#endif
  }
  if (variant == PIPETUNE_EFFETUNE_BACKEND_VARIANT_ARM64_SVE) {
#if defined(__aarch64__)
    return (getauxval(AT_HWCAP) & HWCAP_SVE) != 0u;
#else
    return false;
#endif
  }
  return false;
}

int main(int argc, char **argv) {
  if (argc < 11) {
    std::fprintf(stderr,
                 "usage: effetune_backend_artifact_test "
                 "AUTO_LEVELER_GOLDEN_F32 BLUETOOTH_SBC_GOLDEN_F32 "
                 "CASSETTE_GOLDEN_F32 "
                 "TAPE_GOLDEN_F32 VINYL_GOLDEN_F32 "
                 "CLICK_GOLDEN_F32 CLIP_GOLDEN_F32 NOISE_GOLDEN_F32 "
                 "SCALAR_SO SIMD_SO [ISA_SIMD_SO...]\n");
    return 2;
  }

  static constexpr std::array autoLevelerParameters = {
      -20.0F, 1000.0F, 12.0F, -36.0F, 1.0F, 10.0F, -96.0F};
  static constexpr std::array bluetoothSbcParameters = {
      35.0F, 0.0F, 3.0F, 0.0F, 100.0F, 0.0F};
  static constexpr std::array tapeParameters = {
      1.0F, 0.0F, 0.0F, 6.0F, 0.15625F, -62.5F, 0.0F, 100.0F};
  static constexpr std::array vinylParameters = {
      120.0F, 0.0F, 2000.0F, 0.0F, 0.0F, 0.0F,
      100.0F, 10.0F, 200.0F, 100.0F, 0.0F, 100.0F};
  static constexpr std::array clickParameters = {50.0F, 1.0F};
  static constexpr std::array clipParameters = {-6.0F, 0.0F};
  static constexpr std::array noiseParameters = {12.0F, 0.0F, 50.0F, 50.0F, 100.0F};
  auto goldenCases = std::array{
      GoldenCase{"Auto Leveler", "AutoLevelerPlugin", 48000.0F, 1093u,
                 6u, 96u, 0xeffe7a59u, autoLevelerParameters, 2.0e-5F,
                 readGoldenAudio(argv[1], "Auto Leveler")},
      GoldenCase{"Bluetooth SBC", "BluetoothSBCSimulatorPlugin", 48000.0F,
                 4097u, 2u, 128u, 0xeffe7a5eu, bluetoothSbcParameters,
                 2.0e-5F, readGoldenAudio(argv[2], "Bluetooth SBC")},
      GoldenCase{"Tape Artifacts", "TapeArtifactsPlugin", 48000.0F, 12000u,
                 2u, 127u, 0xeffe7a5eu, tapeParameters, 1.0e-5F,
                 readGoldenAudio(argv[4], "Tape Artifacts")},
      GoldenCase{"Vinyl Artifacts", "VinylArtifactsPlugin", 48000.0F,
                 2049u, 4u, 65u, 0xeffe7a5cu, vinylParameters, 1.0e-5F,
                 readGoldenAudio(argv[5], "Vinyl Artifacts")},
      GoldenCase{"Click Remover", "ClickRemoverPlugin", 48000.0F,
                 4096u, 1u, 63u, 0xeffe7a5bu, clickParameters, 2.0e-6F,
                 readGoldenAudio(argv[6], "Click Remover")},
      GoldenCase{"Clip Restorer", "ClipRestorerPlugin", 96000.0F,
                 4096u, 2u, 113u, 0xeffe7a5eu, clipParameters, 2.0e-6F,
                 readGoldenAudio(argv[7], "Clip Restorer")},
      GoldenCase{"Noise Reduction", "NoiseReductionPlugin", 44100.0F,
                 8192u, 1u, 1u, 0xeffe7a5cu, noiseParameters, 2.0e-5F,
                 readGoldenAudio(argv[8], "Noise Reduction")}};
  for (const auto &testCase : goldenCases) {
    check(testCase.expected.size() ==
              static_cast<std::size_t>(testCase.frameCount) *
                  testCase.channelCount,
          "official golden size must match its case dimensions");
  }
  const auto pluginRoot = std::filesystem::path(argv[1]).parent_path().parent_path().parent_path().parent_path();
  auto loaded = std::vector<std::pair<std::uint32_t, BackendApi>>{};
  for (auto index = 9; index < argc; ++index) {
    const auto path = std::filesystem::path(argv[index]);
    const auto variant = expectedVariant(path);
    if (!cpuSupports(variant)) {
      continue;
    }
    loaded.emplace_back(variant, loadBackend(path));
  }
  check(!loaded.empty() &&
            loaded.front().first ==
                PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
        "the scalar backend must be loaded first");
  if (!loaded.empty()) {
    auto &scalar = loaded.front().second;
    check(scalar.handle != nullptr, "scalar backend must load");
    if (scalar.handle != nullptr && scalar.abiVersion != nullptr &&
        scalar.buildFlags != nullptr && scalar.backendVariant != nullptr) {
      check(scalar.abiVersion() == EFFETUNE_DSP_ABI_VERSION,
            "scalar backend must use the official EffeTune ABI");
      check((scalar.buildFlags() & ET_BUILD_SIMD) == 0u,
            "scalar backend must clear ET_BUILD_SIMD");
      check(scalar.backendVariant() ==
                PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
            "scalar backend must report its concrete variant");
      checkAllAbiSymbols(scalar.handle);
      checkEffeTuneCatalog(scalar);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "eq/fifteen_band_peq/golden", 1u, 9u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "eq/headphone_eq/golden", 2u);
      checkSharedGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR, pluginRoot);
      checkTubeRuntimeContract(scalar);
      checkCallerFloatingPointState(scalar);
      checkDecayAndQuietInput(scalar);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                          pluginRoot / "modulation/chorus/golden", 10u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                          pluginRoot / "reverb/fdn_reverb/golden", 9u);
      checkUnrelatedInstanceDestruction(scalar);
      checkSfzPreviewTransitions(scalar);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "analyzer/rhythm_analyzer/golden", 6u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           std::filesystem::path(argv[3]).parent_path(), 18u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "resonator/adaptive_prediction_effect/golden", 17u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "reverb/ir_reverb/golden", 13u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "others/sfz_note_player/golden", 13u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "others/soundfont_player/golden", 2u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "analyzer/analog_meter/golden", 6u);
      for (const auto number : {11u, 15u, 16u, 18u, 19u})
        checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                             pluginRoot / "lofi/am_radio_simulator/golden", 1u, number);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "lofi/vinyl_artifacts/golden", 1u, 4u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "modulation/phaser/golden", 1u, 3u);
      for (const auto number : {2u, 6u, 10u, 11u, 13u, 15u})
        checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                             pluginRoot / "saturation/tube_simulator/golden", 1u, number);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "eq/tonal_balance_eq/golden", 6u);
      const auto scalarSpectrum = renderImpulseSpectrum(scalar);
      checkGoldenCases(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                       goldenCases);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "spatial/spatial_mapper/golden", 7u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "lofi/tv_audio_simulator/golden", 6u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "dynamics/attack_tonal_balance/golden", 9u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "saturation/bass_extender/golden", 10u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "basics/bass_management/golden", 3u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "saturation/saturation/golden", 16u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "saturation/dynamic_saturation/golden", 13u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "saturation/exciter/golden", 13u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "saturation/hard_clipping/golden", 16u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "saturation/harmonic_distortion/golden", 12u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "saturation/multiband_saturation/golden", 15u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "dynamics/brickwall_limiter/golden", 8u);
      checkMetadataGoldens(scalar, PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR,
                           pluginRoot / "lofi/mp3_codec_simulator/golden", 11u);

      for (auto index = std::size_t{1}; index < loaded.size(); ++index) {
        const auto expected = loaded[index].first;
        auto &simd = loaded[index].second;
        if (simd.handle == nullptr || simd.abiVersion == nullptr ||
            simd.buildFlags == nullptr || simd.backendVariant == nullptr) {
          continue;
        }
        check(simd.abiVersion() == EFFETUNE_DSP_ABI_VERSION,
              "SIMD backend must use the official EffeTune ABI");
        check((simd.buildFlags() & ET_BUILD_SIMD) != 0u,
              "SIMD backend must set ET_BUILD_SIMD");
        check(simd.backendVariant() == expected,
              "SIMD backend must report its concrete variant");
        checkAllAbiSymbols(simd.handle);
        checkCatalogsMatch(scalar, simd);
        checkMetadataGoldens(simd, expected, pluginRoot / "eq/fifteen_band_peq/golden", 1u, 9u);
        checkMetadataGoldens(simd, expected, pluginRoot / "eq/headphone_eq/golden", 2u);
        checkSharedGoldens(simd, expected, pluginRoot);
        checkTubeRuntimeContract(simd);
        checkCallerFloatingPointState(simd);
        checkDecayAndQuietInput(simd);
        checkMetadataGoldens(simd, expected, pluginRoot / "modulation/chorus/golden", 10u);
        checkMetadataGoldens(simd, expected, pluginRoot / "reverb/fdn_reverb/golden", 9u);
        checkUnrelatedInstanceDestruction(simd);
        checkSfzPreviewTransitions(simd);
        checkMetadataGoldens(simd, expected, pluginRoot / "analyzer/rhythm_analyzer/golden", 6u);
        checkMetadataGoldens(simd, expected, std::filesystem::path(argv[3]).parent_path(), 18u);
        checkMetadataGoldens(simd, expected, pluginRoot / "resonator/adaptive_prediction_effect/golden", 17u);
        checkMetadataGoldens(simd, expected, pluginRoot / "reverb/ir_reverb/golden", 13u);
        checkMetadataGoldens(simd, expected, pluginRoot / "others/sfz_note_player/golden", 13u);
        checkMetadataGoldens(simd, expected, pluginRoot / "others/soundfont_player/golden", 2u);
        checkMetadataGoldens(simd, expected, pluginRoot / "analyzer/analog_meter/golden", 6u);
        for (const auto number : {11u, 15u, 16u, 18u, 19u})
          checkMetadataGoldens(simd, expected, pluginRoot / "lofi/am_radio_simulator/golden", 1u, number);
        checkMetadataGoldens(simd, expected, pluginRoot / "lofi/vinyl_artifacts/golden", 1u, 4u);
        checkMetadataGoldens(simd, expected, pluginRoot / "modulation/phaser/golden", 1u, 3u);
        for (const auto number : {2u, 6u, 10u, 11u, 13u, 15u})
          checkMetadataGoldens(simd, expected, pluginRoot / "saturation/tube_simulator/golden", 1u, number);
        checkMetadataGoldens(simd, expected, pluginRoot / "eq/tonal_balance_eq/golden", 6u);
        checkGoldenCases(simd, expected, goldenCases);
        checkMetadataGoldens(simd, expected, pluginRoot / "spatial/spatial_mapper/golden", 7u);
        checkMetadataGoldens(simd, expected, pluginRoot / "lofi/tv_audio_simulator/golden", 6u);
        checkMetadataGoldens(simd, expected, pluginRoot / "dynamics/attack_tonal_balance/golden", 9u);
        checkMetadataGoldens(simd, expected, pluginRoot / "saturation/bass_extender/golden", 10u);
        checkMetadataGoldens(simd, expected, pluginRoot / "basics/bass_management/golden", 3u);
        checkMetadataGoldens(simd, expected, pluginRoot / "saturation/saturation/golden", 16u);
        checkMetadataGoldens(simd, expected, pluginRoot / "saturation/dynamic_saturation/golden", 13u);
        checkMetadataGoldens(simd, expected, pluginRoot / "saturation/exciter/golden", 13u);
        checkMetadataGoldens(simd, expected, pluginRoot / "saturation/hard_clipping/golden", 16u);
        checkMetadataGoldens(simd, expected, pluginRoot / "saturation/harmonic_distortion/golden", 12u);
        checkMetadataGoldens(simd, expected, pluginRoot / "saturation/multiband_saturation/golden", 15u);
        checkMetadataGoldens(simd, expected, pluginRoot / "dynamics/brickwall_limiter/golden", 8u);
        checkMetadataGoldens(simd, expected, pluginRoot / "lofi/mp3_codec_simulator/golden", 11u);

        const auto simdSpectrum = renderImpulseSpectrum(simd);
        check(scalarSpectrum.size() == simdSpectrum.size(),
              "scalar and SIMD FFT sizes must match");
        if (scalarSpectrum.size() == simdSpectrum.size()) {
          for (auto sample = std::size_t{0};
               sample < scalarSpectrum.size(); ++sample) {
            check(std::abs(scalarSpectrum[sample] - simdSpectrum[sample]) <=
                      1.0e-5F,
                  "scalar and SIMD FFT results must remain within tolerance");
          }
        }

        dlerror();
        check(dlsym(simd.handle, "pffft_transform") == nullptr,
              "PFFFT symbols must remain private");
        static_cast<void>(dlerror());
      }

      dlerror();
      check(dlsym(scalar.handle, "et_kernel_descriptor_VolumePlugin") ==
                nullptr,
            "kernel descriptor symbols must remain private");
      static_cast<void>(dlerror());
    }
  }

  for (auto iterator = loaded.rbegin(); iterator != loaded.rend();
       ++iterator) {
    closeBackend(iterator->second);
  }
  if (failures != 0) {
    std::fprintf(stderr, "%d EffeTune backend artifact check(s) failed\n",
                 failures);
    return 1;
  }
  std::puts("All EffeTune backend artifact tests passed");
  return 0;
}
