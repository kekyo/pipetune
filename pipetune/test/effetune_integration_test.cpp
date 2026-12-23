/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include "dsp_catalog.h"
#include "dsp_backend_loader.h"
#include <pipetune/dsp_backend.h>
#include <pipetune/dsp_pipeline.h>
#include <pipetune/version.h>

#include <array>
#include <bit>
#include <cmath>
#include <iostream>
#include <vector>

static int failures = 0;

static bool check(bool condition, std::string_view message) {
  if (!condition) {
    std::cerr << message << '\n';
    ++failures;
  }
  return condition;
}

static void testLiveReverb(const pipetune_live_api &api) {
  const auto engine = std::unique_ptr<pipetune_engine, decltype(api.engineDestroy)>(api.engineCreate(), api.engineDestroy);
  auto *e = engine.get();
  if (!check(e && api.enginePrepare(e, 48000, 2, 128, 0) == ET_OK, "live engine preparation")) return;
  const auto id = api.instanceCreate(e, "IRReverbPlugin");
  const auto *ir = pipetune::findDspByTypeName("IRReverbPlugin");
  const auto params = std::array{0.f, 1.f, 1.f, 0.f, 0.f, 0.f, 0.f};
  if (!check(id && ir && api.instanceSetParams(e, id, params.data(), params.size(), ir->hash, 0) == ET_OK,
             "IR Reverb must accept a wet-only setting")) return;
  auto data = std::array<std::uint32_t, 8 + 257>{0x31415445u, 1, 257, 48000, 1};
  const auto info = pipetune_effetune_asset_info_v1{1, 257, 1, 128, 1, 0, 0, 2, 16u * 1024u * 1024u, sizeof(data)};
  const auto bytes = reinterpret_cast<const std::uint8_t *>(data.data());
  const auto prepare = [&](float value) {
    auto change = std::unique_ptr<pipetune_asset_change, decltype(api.deleteAsset)>(api.newAsset(), api.deleteAsset);
    data[8] = std::bit_cast<std::uint32_t>(value);
    if (!check(change && api.captureAsset(e, id, change.get()) == ET_OK &&
        api.prepareAsset(change.get(), &info, bytes, sizeof(data), ET_ASSET_F32_MULTICH) == ET_OK,
        "prepare impulse response outside the processing block")) change.reset();
    return change;
  };
  auto stale = prepare(0.75f);
  for (auto gain : {0.5f, -0.25f}) {
    auto update = prepare(gain);
    if (!check(update && api.applyAsset(e, update.get()) == ET_OK, "install live impulse response")) return;
    check(stale && api.applyAsset(e, stale.get()) == ET_ERR_STATE, "a superseded impulse must not replace the live one");
    auto pcm = std::array<float, 256>{};
    for (auto block = 0; block < 64; ++block) {
      pcm.fill(0.f);
      if (block == 62) pcm.front() = 1.f;
      if (!check(api.instanceProcess(e, id, pcm.data(), 2, 128, block / 375.0) == ET_OK,
                 "render the current response")) return;
    }
    check(api.instanceAssetState(e, id, 0) == ET_ASSET_STATE_ACTIVE &&
        std::abs(pcm.front() - gain) < 0.0002f, "the latest impulse must sound after 128 frames");
  }
  auto clear = std::unique_ptr<pipetune_asset_change, decltype(api.deleteAsset)>(api.newAsset(), api.deleteAsset);
  check(clear && api.captureAsset(e, id, clear.get()) == ET_OK &&
      api.prepareAsset(clear.get(), nullptr, nullptr, 0, 0) == ET_OK && api.applyAsset(e, clear.get()) == ET_OK &&
      api.instanceAssetState(e, id, 0) == ET_ASSET_STATE_NONE, "clear a resident impulse response");
}

static void testAnalyzerParameters(const pipetune::DspBackendApi &api) {
  for (const auto rhythm : {true, false}) {
    const auto engine = api.engineCreate();
    if (!check(engine != 0, "analyzer engine must be created")) continue;
    if (check(api.enginePrepare(engine, 48000, 2, 64, 0) == ET_OK,
              "analyzer engine must prepare")) {
      const auto instance = api.instanceCreate(engine,
          rhythm ? "RhythmAnalyzerPlugin" : "NoteSpectrogramPlugin");
      if (check(instance != 0, "analyzer instance must be created")) {
        for (const auto enabled : {0.0F, 1.0F}) {
          const auto parameters = rhythm ? std::array{40.0F, 240.0F, 0.0F, enabled} :
              std::array{28.0F, 91.0F, 0.0F, enabled};
          check(api.instanceSetParams(engine, instance, parameters.data(), parameters.size(),
                                      rhythm ? 0xf854c585u : 0xb8518943u, 0) == ET_OK,
                "the shared backend must accept the four-float analyzer parameters");
          auto audio = std::array<float, 128>{};
          audio.fill(0.125F);
          check(api.instanceProcess(engine, instance, audio.data(), 2, 64, 0) == ET_OK,
                "the shared backend must process the staged analyzer parameters");
          for (const auto sample : audio)
            check(sample == 0.125F, "analyzers without metronome clicks must preserve PCM");
        }
      }
    }
    api.engineDestroy(engine);
  }
}

static void testMatrixReset(const pipetune::DspBackendApi &api) {
  const auto *definition = pipetune::findDspByTypeName("MatrixPlugin");
  if (!check(definition != nullptr, "Matrix must be available")) return;
  for (const auto resetEngine : {false, true}) {
    for (const auto applyBeforeReset : {false, true}) {
      for (const auto empty : {false, true}) {
        const auto engine = api.engineCreate();
        if (!check(engine != 0, "Matrix reset engine must be created")) continue;
        if (!check(api.enginePrepare(engine, 48000, 4, 64, 0) == ET_OK,
                   "Matrix reset engine must prepare")) {
          api.engineDestroy(engine);
          continue;
        }
        const auto instance = api.instanceCreate(engine, "MatrixPlugin");
        if (!check(instance != 0, "Matrix reset instance must be created")) {
          api.engineDestroy(engine);
          continue;
        }
        const auto render = [&]() {
          auto audio = std::array{0.25F, 0.125F, 0.75F, 0.5F};
          check(api.instanceProcess(engine, instance, audio.data(), 4, 1, 0) == ET_OK,
                "Matrix must process after reset");
          return audio;
        };
        check(render() == std::array{0.25F, 0.125F, 0.0F, 0.0F},
              "a new Matrix instance must start with stereo routing");
        // Keep inputs 1/2 and mix both into output 3 (mx = "00021113").
        auto routes = std::array<std::uint8_t, 16>{
            1, 0, 4, 0, 0, 0, 0, 0, 2, 0, 1, 1, 0, 1, 2, 0};
        if (empty) routes[2] = 0;
        check(api.instanceSetParams(engine, instance, nullptr, 0, definition->hash, 0) == ET_OK &&
                  api.instanceSetParamBytes(engine, instance, routes.data(), empty ? 4 : routes.size(),
                                            definition->hash, 0) == ET_OK,
              "Matrix routes must be staged");
        const auto expected = empty ? std::array<float, 4>{} : std::array{0.25F, 0.125F, 0.375F, 0.0F};
        if (applyBeforeReset) check(render() == expected, "Matrix must apply staged routes");
        for (auto repeat = 0; repeat < 2; ++repeat) {
          check((resetEngine ? api.engineReset(engine) : api.instanceReset(engine, instance)) == ET_OK,
                "Matrix instance and engine resets must succeed");
          check(render() == expected,
                "Matrix reset must retain active and pending routes, including empty routing");
        }
        api.engineDestroy(engine);
      }
    }
  }
}

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  check(pipetune::effetuneVersion() == "2.23.0", "the embedded app version must be 2.23.0");
  check(pipetune::generatedDspCatalog().size() == 122, "the app catalog must contain 122 DSPs");
  const auto *tuning = pipetune::findDspByDisplayName("Just Intonation");
  if (check(tuning && tuning->typeName == "JustIntonationPlugin", "Just Intonation must be registered")) {
    const auto defaults = pipetune::packDspParameters(*tuning, nullptr);
    check(defaults.error.empty() && defaults.floats == std::vector<float>{0, 2},
          "Just Intonation must default to C with automatic mode");
    check(tuning->assetCapacities[0] == 16u * 1024u * 1024u && !tuning->requiresExternalAssets,
          "Just Intonation's validation slot must not require a file for playback");
  }
  struct Contract {
    const char *type;
    std::uint32_t hash;
    std::uint32_t floats;
    std::uint32_t assetBytes;
  };
  for (const auto &contract : std::array{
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
    const auto *definition = pipetune::findDspByTypeName(contract.type);
    if (!check(definition != nullptr, contract.type)) continue;
    check(definition->hash == contract.hash && definition->floatCount == contract.floats &&
              definition->assetCapacities[0] == contract.assetBytes &&
              definition->requiresExternalAssets == (contract.assetBytes != 0),
          "new app parameter and asset contracts must match the native kernels");
  }

  if (const auto *player = pipetune::findDspByDisplayName("SoundFont Player")) {
    const auto defaults = pipetune::packDspParameters(*player, nullptr);
    check(defaults.error.empty() &&
              defaults.floats == std::vector<float>{0, 256, 0, 0, 1, -1, 0, 0, 1, 1, 1, 0, 0, 0, 0},
          "SoundFont Player must pack the voice, preview, MIDI and tuning defaults");
  }

  const auto discovered = pipetune::discoverDspBackends();
  auto backends = std::vector{discovered.scalar.backend};
  for (const auto &variant : discovered.simdVariants)
    if (variant.backend != nullptr) backends.push_back(variant.backend);
  for (const auto &backend : backends) {
    if (!check(backend != nullptr, "the scalar backend must be available")) continue;
    const auto &api = pipetune::dspBackendApi(*backend);
    auto incomplete = *api.live;
    auto candidate = api;
    candidate.live = &incomplete;
    incomplete.applyAsset = nullptr;
    check(!candidate.hasLiveEngine(), "reject a native table missing asset publication");
    incomplete = *api.live;
    incomplete.publishRoute = nullptr;
    check(!candidate.hasLiveEngine(), "reject a native table missing routing publication");
    testLiveReverb(*api.live);
    testAnalyzerParameters(api);
    testMatrixReset(api);
    const auto engine = api.engineCreate();
    if (check(engine != 0, "the backend must create an engine")) {
      if (check(api.enginePrepare(engine, 48000.0F, 2u, 64u, 0u) == ET_OK,
                "the backend must prepare its engine")) {
        const auto instance = api.instanceCreate(engine, "SFZNotePlayerPlugin");
        if (check(instance != 0, "the backend must create SoundFont Note Player")) {
          const auto parameters = std::array<float, 21>{
              0.1F, -60, 0, 21, 108, 64, 100, 0, 0, 0, 1, 1, 1, 0, 40, 50, 0, -1, 100, 1, -1};
          check(api.instanceSetParams(engine, instance, parameters.data(), parameters.size(),
                                      0x3785c6edu, 0u) == ET_OK,
                "the backend must accept the SFZ Event detection parameters");
        }
      }
      api.engineDestroy(engine);
    }
    const auto loaded = pipetune::loadDspPipeline(argv[1],
        {.sampleRate = 48000.0F, .maxChannels = 2u, .maxFrames = 64u}, backend);
    if (!check(loaded.pipeline != nullptr, loaded.error)) continue;
    check(loaded.warnings.empty() && loaded.pipeline->activePluginCount() == 1u &&
              loaded.pipeline->latencyFrames() == 0u,
          "Adaptive Prediction must execute without an asset or added latency");
    auto audio = std::array<float, 128>{};
    for (auto block = 0u; block < 20u; ++block) {
      for (auto frame = 0u; frame < 64u; ++frame) {
        audio[frame] = 0.125F;
        audio[64u + frame] = -0.25F;
      }
      check(loaded.pipeline->process(audio, 2u, 64u, block * 64.0 / 48000.0) ==
                pipetune::ProcessStatus::ok,
            "the minimal preset must process PCM");
    }
    for (auto frame = 0u; frame < 64u; ++frame)
      check(std::abs(audio[frame] - 0.0625F) < 1e-6F &&
                std::abs(audio[64u + frame] + 0.125F) < 1e-6F,
            "original-only Adaptive Prediction must apply its gain to both selected channels");
  }
  return failures == 0 ? 0 : 1;
}
