/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include "pipetune/dsp_pipeline.h"
#include "pipetune/dsp_backend.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

static bool fail(std::string_view message) {
  std::cerr << message << '\n';
  return false;
}

static bool check(bool condition, std::string_view message) {
  return condition ? true : fail(message);
}

static std::filesystem::path writePreset(const std::filesystem::path &directory,
                                         std::string_view name, std::string_view json) {
  const auto path = directory / name;
  auto stream = std::ofstream(path, std::ios::binary);
  stream.write(json.data(), static_cast<std::streamsize>(json.size()));
  return path;
}

static bool approximately(float actual, float expected, float tolerance = 1.0e-6F) {
  return std::abs(actual - expected) <= tolerance;
}

static bool testBypassPipeline() {
  const auto result = pipetune::createBypassDspPipeline(
      {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  if (!check(result.pipeline != nullptr, result.error) ||
      !check(result.pipeline->sampleRate() == 48000.0F,
             "bypass pipeline must report its prepared sample rate") ||
      !check(result.pipeline->maxChannels() == 2,
             "bypass pipeline must report its prepared channel count") ||
      !check(result.pipeline->maxFrames() == 64,
             "bypass pipeline must report its prepared frame count") ||
      !check(result.pipeline->activePluginCount() == 0,
             "bypass pipeline must not contain native DSP nodes") ||
      !check(result.pipeline->latencyFrames() == 0,
             "bypass pipeline must not add latency")) {
    return false;
  }

  auto samples =
      std::vector<float>{0.75F, -0.25F, 0.125F, -0.5F, 0.25F, -0.125F};
  const auto original = samples;
  if (!check(result.pipeline->process(samples, 2, 3, 1.5) ==
                 pipetune::ProcessStatus::ok,
             "bypass pipeline processing failed") ||
      !check(samples == original,
             "bypass pipeline must leave every PCM sample unchanged")) {
    return false;
  }

  auto invalid = std::vector<float>{0.5F};
  return check(result.pipeline->process(invalid, 2, 1, 1.5) ==
                   pipetune::ProcessStatus::invalidBuffer,
               "bypass pipeline must retain runtime buffer validation");
}

static bool testCanonicalPreset(const std::filesystem::path &directory) {
  const auto path = writePreset(
      directory, "canonical.effetune_preset",
      R"json({
        "name": "Native pipeline",
        "pipeline": [
          {"name":"Section","enabled":false,"parameters":{}},
          {"name":"Volume","enabled":true,"parameters":{"vl":24},"channel":"A"},
          {"name":"Section","enabled":true,"parameters":{}},
          {"name":"Future DSP","enabled":true,"parameters":{}},
          {"name":"IR Reverb","enabled":true,"parameters":{}},
          {"name":"Room EQ","enabled":true,"parameters":{}},
          {"name":"Volume","enabled":true,"parameters":{"vl":-6},"channel":"A"}
        ],
        "timestamp": 1
      })json");
  const auto result =
      pipetune::loadDspPipeline(path, {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  if (!check(result.pipeline != nullptr, result.error)) {
    return false;
  }
  if (!check(result.warnings.size() == 3 &&
                 std::ranges::count_if(result.warnings, [](const auto &warning) {
                   return warning.state == pipetune::PresetEntryState::ignored;
                 }) == 1,
             "canonical preset must report the unknown DSP and the unassigned active IR and Room EQ") ||
      !check(result.pipeline->activePluginCount() == 3,
             "disabled sections must omit their DSP nodes")) {
    return false;
  }

  auto samples = std::vector<float>{1.0F, -0.5F, 0.25F, -1.0F, 0.5F, -0.25F};
  if (!check(result.pipeline->process(samples, 2, 3, 0.0) == pipetune::ProcessStatus::ok,
             "canonical preset processing failed")) {
    return false;
  }
  const auto gain = std::pow(10.0F, -6.0F / 20.0F);
  const auto expected = std::vector<float>{gain, -0.5F * gain, 0.25F * gain,
                                           -gain, 0.5F * gain, -0.25F * gain};
  for (std::size_t index = 0; index < samples.size(); ++index) {
    if (!check(approximately(samples[index], expected[index]),
               "canonical preset PCM output differs from EffeTune DSP output")) {
      return false;
    }
  }
  return true;
}

static bool testPresetEntries(const std::filesystem::path &directory) {
  const auto path = writePreset(directory, "entries.effetune_preset", R"json({
    "pipeline": [
      {"name":"Volume","enabled":true,"parameters":{"vl":-6}},
      {"nm":"Volume","en":0},
      {"name":"Spectrum Analyzer","enabled":true},
      {"name":"Pitch Meter","enabled":false},
      {"name":"Future DSP","enabled":true},
      {"name":"IR Reverb","enabled":true},
      {"name":"Crosstalk Cancellation","enabled":true},
      {"name":"Section","enabled":false},
      {"name":"Volume","enabled":true},
      {"name":"Section","enabled":true},
      {"nm":"Volume"},
      {"name":"Tonal Balance EQ","parameters":{"am":0}},
      {"name":"Rhythm Analyzer","parameters":{"ck":false}},
      {"name":"Analog Meter","inputBus":1,"outputBus":0},
      {"name":"Rhythm Analyzer","enabled":false,"parameters":{"ck":true}},
      {"name":"Section","enabled":false},
      {"name":"Tonal Balance EQ"},
      {"name":"Analog Meter","enabled":false}
    ]})json");
  const auto loaded = pipetune::loadDspPipeline(
      path, {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64},
      {.measurementDirectory = directory / "missing-measurements"});
  using State = pipetune::PresetEntryState;
  const auto expected = std::vector<pipetune::PresetEntry>{
      {"Volume", State::enabled}, {"Volume", State::off},
      {"Spectrum Analyzer", State::ignored}, {"Pitch Meter", State::ignored},
      {"Future DSP", State::ignored}, {"IR Reverb", State::enabled},
      {"Crosstalk Cancellation", State::ignored}, {"Section", State::off},
      {"Volume", State::off}, {"Section", State::enabled},
      {"Volume", State::enabled}, {"Tonal Balance EQ", State::enabled},
      {"Rhythm Analyzer", State::enabled}, {"Analog Meter", State::ignored},
      {"Rhythm Analyzer", State::off}, {"Section", State::off},
      {"Tonal Balance EQ", State::off}, {"Analog Meter", State::ignored}};
  if (!check(loaded.pipeline != nullptr, loaded.error) ||
      !check(std::ranges::equal(loaded.pipeline->presetEntries(), expected,
                 [](const auto &actual, const auto &expected) {
                   return actual.name == expected.name && actual.state == expected.state;
                 }),
             "loaded entries must preserve order and distinguish enabled, off and ignored") ||
      !check(loaded.pipeline->activePluginCount() == 5,
             "entry reporting must match the prepared DSPs")) {
    return false;
  }
  std::filesystem::remove(path);
  const auto rebuilt = pipetune::rebuildDspPipeline(
      *loaded.pipeline, {.sampleRate = 96000.0F, .maxChannels = 2, .maxFrames = 64});
  const auto bypass = pipetune::createBypassDspPipeline(
      {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  return check(rebuilt.pipeline != nullptr, rebuilt.error) &&
         check(std::ranges::equal(rebuilt.pipeline->presetEntries(), loaded.pipeline->presetEntries()),
               "recipe rebuilds must retain all entry states and preparation diagnostics") &&
         check(bypass.pipeline->presetEntries().empty(),
               "an unloaded bypass pipeline must have no entries");
}

static bool testDefaultChannelSelection(const std::filesystem::path &directory) {
  const auto path = writePreset(directory, "default-channels.effetune_preset",
      R"({"pipeline":[{"name":"Polarity Inversion"},{"name":"Volume","channel":null,"parameters":{"vl":-6}}]})");
  const auto gain = std::pow(10.0F, -6.0F / 20.0F);
  for (const auto channels : {1u, 2u, 3u}) {
    const auto loaded = pipetune::loadDspPipeline(path, {48000, channels, 64});
    if (!check(loaded.pipeline != nullptr, loaded.error)) return false;
    auto pcm = std::vector<float>(channels, 0.5F);
    if (!check(loaded.pipeline->process(pcm, channels, 1, 0) == pipetune::ProcessStatus::ok,
               "default channel selection must process the prepared layout")) return false;
    for (auto ch = 0u; ch < channels; ++ch)
      if (!check(approximately(pcm[ch], ch < 2 ? -0.5F * gain : 0.5F),
                 "omitted and null channels must process mono or the first stereo pair")) return false;
  }
  return true;
}

static bool testLegacyPreset(const std::filesystem::path &directory) {
  const auto path = writePreset(
      directory, "legacy.effetune_preset",
      R"json({"plugins":[{"nm":"Polarity Inversion","en":true,"ch":"A"}]})json");
  const auto result =
      pipetune::loadDspPipeline(path, {.sampleRate = 44100.0F, .maxChannels = 1, .maxFrames = 32});
  if (!check(result.pipeline != nullptr, result.error)) {
    return false;
  }
  auto samples = std::vector<float>{0.75F, -0.25F};
  if (!check(result.pipeline->process(samples, 1, 2, 1.0) == pipetune::ProcessStatus::ok,
             "legacy preset processing failed")) {
    return false;
  }
  return check(samples == std::vector<float>({-0.75F, 0.25F}),
               "legacy short-form parameters must be applied");
}

static bool containsWarning(const std::vector<pipetune::PipelineWarning> &warnings,
                            std::string_view expected) {
  return std::ranges::any_of(warnings, [expected](const auto &warning) {
    return warning.pluginName == expected;
  });
}

static bool testEffeTune26Pipeline(const std::filesystem::path &directory) {
  const auto path = writePreset(
      directory, "effetune-2.6.effetune_preset",
      R"json({
        "pipeline": [
          {"name":"SBC Codec Simulator","enabled":true,"parameters":{"bp":35}},
          {"name":"Cassette Artifacts","enabled":true,"parameters":{"dg":"Consumer"}},
          {"name":"G.726 Simulator","enabled":true,"parameters":{"br":"32"}},
          {"name":"GSM-FR Simulator","enabled":true,"parameters":{"tc":1}},
          {"name":"MP3 Codec Simulator","enabled":true,"parameters":{"br":"64"}},
          {"name":"Tape Artifacts","enabled":true,"parameters":{"sp":"15"}},
          {"name":"Tube Simulator","enabled":true,"parameters":{"tp":"12AX7"}},
          {"name":"AM Radio Simulator","enabled":true,"parameters":{"rd":true}},
          {"name":"FM Radio Simulator","enabled":true,"parameters":{"rd":true}},
          {"name":"SW Radio Simulator","enabled":true,"parameters":{"rd":true,"mo":"USB","bf":125}},
          {"name":"Auto Filter","enabled":true,"parameters":{}},
          {"name":"Auto Pan","enabled":true,"parameters":{}},
          {"name":"Chorus","enabled":true,"parameters":{}},
          {"name":"Frequency Shifter","enabled":true,"parameters":{}},
          {"name":"Phaser","enabled":true,"parameters":{}},
          {"name":"Pitch Shifter HQ","enabled":true,"parameters":{}},
          {"name":"Rotary Speaker","enabled":true,"parameters":{}},
          {"name":"Bandwidth Extender","enabled":true,"parameters":{}},
          {"name":"Phase Select EQ","enabled":true,"parameters":{}},
          {"name":"MD Simulator","enabled":true,"parameters":{"md":"LP2 (132 kbps)"}},
          {"name":"FIR Crossover","enabled":true,"parameters":{}},
          {"name":"5Band FIR PEQ","enabled":true,"parameters":{}},
          {"name":"Group Delay EQ","enabled":true,"parameters":{}},
          {"name":"Group Delay PEQ","enabled":true,"parameters":{}},
          {"name":"Room EQ","enabled":true,"parameters":{}},
          {"name":"IR Reverb","enabled":true,"parameters":{}}
        ]
      })json");
  const auto result = pipetune::loadDspPipeline(
      path,
      {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  if (!check(result.pipeline != nullptr, result.error) ||
      !check(result.pipeline->activePluginCount() == 26,
             "EffeTune generated-asset DSP nodes must become active") ||
      !check(result.warnings.size() == 2 &&
                 std::ranges::count_if(result.warnings, [](const auto &warning) {
                   return warning.state == pipetune::PresetEntryState::ignored;
                 }) == 0,
             "unassigned Room EQ and IR must remain active with diagnostics") ||
      !check(containsWarning(result.warnings, "Room EQ"),
             "unassigned Room EQ must be identified as active with a warning")) {
    return false;
  }

  auto samples = std::vector<float>(128u, 0.0F);
  return check(result.pipeline->process(samples, 2, 64, 0.0) ==
                   pipetune::ProcessStatus::ok,
               "EffeTune 2.6 DSP nodes must process audio") &&
         check(std::ranges::all_of(samples, [](float value) {
                 return std::isfinite(value);
               }),
               "EffeTune 2.6 DSP output must remain finite");
}

static bool testGeneratedAssetDsp(const std::filesystem::path &directory) {
  struct GeneratedAssetCase {
    std::string_view filename;
    std::string_view plugin;
    std::string_view parameters;
    std::uint32_t channels;
    std::uint32_t expectedLatency;
    bool expectAdditionalChannelOutput;
    bool expectGainIncrease;
  };
  static constexpr std::array cases = {
      GeneratedAssetCase{
          "fir-crossover.effetune_preset", "FIR Crossover",
          R"json({"lt":"0","bc":4,"pm":"min","tp":8192,"f1":500,"s1":-48,"f2":1500,"s2":-72,"f3":5000,"s3":-96})json",
          16u, 0u, true, false},
      GeneratedAssetCase{
          "five-band-fir-peq.effetune_preset", "5Band FIR PEQ",
          R"json({"lt":"0","pm":"min","tp":8192,"f2":1000,"g2":6,"q2":1,"t2":"pk","e2":true})json",
          2u, 0u, false, true},
      GeneratedAssetCase{
          "group-delay-eq.effetune_preset", "Group Delay EQ",
          R"json({"lt":"0","tp":4096,"d0":-1,"d7":2,"d14":1})json",
          2u, 2048u, false, false},
      GeneratedAssetCase{
          "group-delay-peq.effetune_preset", "Group Delay PEQ",
          R"json({"lt":"0","tp":4096,"t0":"pk","f0":1000,"d0":2,"q0":1,"e0":true})json",
          2u, 2048u, false, false}};

  for (const auto &testCase : cases) {
    const auto preset =
        "{\"pipeline\":[{\"name\":\"" + std::string(testCase.plugin) +
        "\",\"enabled\":true,\"channel\":\"A\",\"parameters\":" +
        std::string(testCase.parameters) + "}]}";
    const auto path = writePreset(directory, testCase.filename, preset);
    const auto result = pipetune::loadDspPipeline(
        path,
        {.sampleRate = 48000.0F,
         .maxChannels = testCase.channels,
         .maxFrames = 128u});
    if (!check(result.pipeline != nullptr, result.error) ||
        !check(result.pipeline->activePluginCount() == 1u,
               "generated-asset DSP must become active") ||
        !check(result.warnings.empty(),
               "generated-asset DSP must not be reported as omitted") ||
        !check(result.pipeline->latencyFrames() == testCase.expectedLatency,
               "generated-asset DSP must report its designed latency")) {
      return false;
    }

    auto inputEnergy = 0.0;
    auto outputEnergy = 0.0;
    auto additionalChannelEnergy = 0.0;
    for (auto block = std::uint32_t{0}; block < 48u; ++block) {
      auto samples = std::vector<float>(testCase.channels * 128u, 0.0F);
      for (auto frame = std::uint32_t{0}; frame < 128u; ++frame) {
        const auto sample = static_cast<float>(
            std::sin(2.0 * std::numbers::pi * 1000.0 *
                     static_cast<double>(block * 128u + frame) / 48000.0));
        samples[frame] = sample;
        samples[128u + frame] = sample * 0.5F;
      }
      if (!check(result.pipeline->process(samples, testCase.channels, 128u,
                                          block * 128.0 / 48000.0) ==
                     pipetune::ProcessStatus::ok,
                 "generated-asset DSP must process audio") ||
          !check(std::ranges::all_of(samples, [](float value) {
                   return std::isfinite(value);
                 }),
                 "generated-asset DSP output must remain finite")) {
        return false;
      }
      if (block >= 32u) {
        for (auto frame = std::uint32_t{0}; frame < 128u; ++frame) {
          const auto sample = std::sin(
              2.0 * std::numbers::pi * 1000.0 *
              static_cast<double>(block * 128u + frame) / 48000.0);
          inputEnergy += sample * sample * 1.25;
        }
        for (const auto sample : samples) {
          outputEnergy += static_cast<double>(sample) * sample;
        }
        for (auto channel = std::uint32_t{2}; channel < testCase.channels;
             ++channel) {
          for (auto frame = std::uint32_t{0}; frame < 128u; ++frame) {
            const auto sample = samples[channel * 128u + frame];
            additionalChannelEnergy +=
                static_cast<double>(sample) * sample;
          }
        }
      }
    }
    if (!check(outputEnergy > 0.01,
               "generated-asset DSP must produce audible output after preparation") ||
        (testCase.expectAdditionalChannelOutput &&
         !check(additionalChannelEnergy > inputEnergy * 0.001,
                "FIR Crossover must route filtered audio to additional output channels")) ||
        (testCase.expectGainIncrease &&
         !check(outputEnergy > inputEnergy * 1.5,
                "5Band FIR PEQ must apply the requested 1 kHz gain"))) {
      return false;
    }
  }
  return true;
}

static bool testFirCrossoverRouting(const std::filesystem::path &directory) {
  const auto discovered = pipetune::discoverDspBackends();
  auto backends = std::vector<std::shared_ptr<const pipetune::DspBackend>>{
      discovered.scalar.backend};
  for (const auto &variant : discovered.simdVariants) {
    if (variant.backend != nullptr) backends.push_back(variant.backend);
  }
  for (const auto &backend : backends) {
    if (!check(backend != nullptr, "FIR tests require the scalar backend")) return false;
    for (const auto channels : {2u, 4u, 6u, 8u, 16u}) {
      for (const auto selection : {"", "34", "A"}) {
        if (channels == 2u && std::string_view(selection) == "34") continue;
        if (channels != 2u && std::string_view(selection) == "A") continue;
        for (const auto transfer : {false, true}) {
          const auto routing = transfer ? ",\"inputBus\":0,\"outputBus\":1" : "";
          const auto returnNode = transfer ?
              ",{\"name\":\"Volume\",\"channel\":\"A\",\"parameters\":{},\"inputBus\":1,\"outputBus\":0}" : "";
          const auto path = writePreset(directory, "fir-pair.effetune_preset",
              "{\"pipeline\":[{\"name\":\"FIR Crossover\",\"channel\":\"" +
              std::string(selection) + "\",\"parameters\":{\"pm\":\"lin\",\"tp\":8192,\"lt\":\"128\",\"bc\":4}" + routing + "}" + returnNode + "]}");
          const auto result = pipetune::loadDspPipeline(path,
              {.sampleRate = 48000.0F, .maxChannels = channels, .maxFrames = 64}, backend);
          if (!check(result.pipeline != nullptr, result.error) ||
              !check(result.warnings.empty(), "stereo FIR must not warn") ||
              !check(result.pipeline->activePluginCount() == (transfer ? 2u : 1u),
                     "stereo FIR must retain its routing node") ||
              !check(result.pipeline->latencyFrames() == 0, "stereo FIR must have zero latency")) return false;
          auto samples = std::vector<float>(channels * 64u);
          for (auto index = std::size_t{0}; index < samples.size(); ++index)
            samples[index] = static_cast<float>(static_cast<int>(index % 19u) - 9) / 32.0F;
          const auto original = samples;
          if (!check(result.pipeline->process(samples, channels, 64, 0.0) == pipetune::ProcessStatus::ok,
                     "stereo FIR routing must process audio")) return false;
          const auto first = std::string_view(selection) == "34" ? 2u : 0u;
          for (auto channel = 0u; channel < channels; ++channel) {
            const auto gain = transfer && channel >= first && channel < first + 2u ? 2.0F : 1.0F;
            for (auto frame = 0u; frame < 64u; ++frame)
              if (!check(samples[channel * 64u + frame] == gain * original[channel * 64u + frame],
                         "stereo FIR must preserve PCM and the selected bus transfer")) return false;
          }
        }
      }
    }
    for (const auto channels : {1u, 3u, 4u}) {
      const auto path = writePreset(directory, "fir-invalid-width.effetune_preset",
          "{\"pipeline\":[{\"name\":\"FIR Crossover\",\"channel\":\"" +
          std::string(channels == 4u ? "1" : "A") + "\",\"parameters\":{}}]}");
      const auto result = pipetune::loadDspPipeline(path,
          {.sampleRate = 48000.0F, .maxChannels = channels, .maxFrames = 64}, backend);
      if (!check(result.pipeline != nullptr, result.error) ||
          !check(result.warnings.size() == 1 && containsWarning(result.warnings, "FIR Crossover"),
                 "mono and odd FIR widths must warn") ||
          !check(result.pipeline->activePluginCount() == 0 && result.pipeline->latencyFrames() == 0,
                 "unsupported FIR widths must omit the node")) return false;
    }
  }
  return true;
}

static bool testFirCrossoverBands(const std::filesystem::path &directory) {
  const auto path = writePreset(directory, "fir-bands.effetune_preset", R"json(
    {"pipeline":[{"name":"FIR Crossover","channel":"A","parameters":
      {"pm":"lin","tp":8192,"lt":"128","bc":4,"f1":500,"f2":2000,"f3":8000,"s1":-96,"s2":-96,"s3":-96}}]})json");
  const auto source = pipetune::loadDspPipeline(path,
      {.sampleRate = 48000.0F, .maxChannels = 4, .maxFrames = 128});
  if (!check(source.pipeline != nullptr, source.error)) return false;
  std::filesystem::remove(path);
  const auto discovered = pipetune::discoverDspBackends();
  auto backends = std::vector<std::shared_ptr<const pipetune::DspBackend>>{discovered.scalar.backend};
  for (const auto &variant : discovered.simdVariants) {
    if (variant.backend != nullptr) backends.push_back(variant.backend);
  }
  for (const auto &backend : backends) {
    const auto stereo = pipetune::rebuildDspPipeline(*source.pipeline,
        {.sampleRate = 96000.0F, .maxChannels = 2, .maxFrames = 128}, backend);
    if (!check(stereo.pipeline != nullptr, stereo.error) ||
        !check(stereo.warnings.empty() && stereo.pipeline->latencyFrames() == 0,
               "rebuild to stereo must discard crossover latency")) return false;
    auto impulse = std::vector<float>(256u, 0.0F);
    impulse[0] = 1.0F;
    impulse[128] = -0.5F;
    const auto expected = impulse;
    if (!check(stereo.pipeline->process(impulse, 2, 128, 0.0) == pipetune::ProcessStatus::ok && impulse == expected,
               "rebuilt stereo FIR must pass an impulse unchanged")) return false;
    for (const auto channels : {4u, 6u, 8u, 16u}) {
      const auto rate = channels == 6u ? 96000.0F : 48000.0F;
      const auto bands = std::min(channels / 2u, 4u);
      const auto frequencies = std::array{100.0, 1000.0, 4000.0, 16000.0};
      for (auto band = 0u; band < bands; ++band) {
        const auto result = pipetune::rebuildDspPipeline(*stereo.pipeline,
            {.sampleRate = rate, .maxChannels = channels, .maxFrames = 128}, backend);
        if (!check(result.pipeline != nullptr, result.error) ||
            !check(result.warnings.empty() && result.pipeline->activePluginCount() == 1,
                   "multichannel FIR must regenerate its asset after stereo rebuild") ||
            !check(result.pipeline->latencyFrames() == 4224u,
                   "linear FIR must report head block plus filter delay")) return false;
        auto energy = std::array<double, 16>{};
        for (auto block = 0u; block < 160u; ++block) {
          auto samples = std::vector<float>(channels * 128u, 0.25F);
          for (auto frame = 0u; frame < 128u; ++frame) {
            const auto value = static_cast<float>(std::sin(2.0 * std::numbers::pi * frequencies[band] *
                (block * 128u + frame) / rate));
            samples[frame] = value;
            samples[128u + frame] = value * 0.5F;
          }
          if (!check(result.pipeline->process(samples, channels, 128, block * 128.0 / rate) == pipetune::ProcessStatus::ok,
                     "multichannel FIR must process frequency probes")) return false;
          if (block >= 128u) {
            for (auto channel = 0u; channel < channels; ++channel)
              for (auto frame = 0u; frame < 128u; ++frame)
                energy[channel] += static_cast<double>(samples[channel * 128u + frame]) * samples[channel * 128u + frame];
          }
        }
        if (!check(energy[band * 2u] > 100.0, "FIR must retain the requested frequency in its band") ||
            !check(std::abs(energy[band * 2u + 1u] / energy[band * 2u] - 0.25) < 0.001,
                   "FIR must retain independent left and right gains")) return false;
        for (auto channel = 0u; channel < channels; ++channel) {
          if (channel / 2u != band &&
              !check(energy[channel] < energy[band * 2u] * 0.01,
                     "FIR must reject other bands and clear unused output channels")) return false;
        }
      }
    }
  }
  // Wait in sample frames for asset preparation before measuring the impulse.
  for (auto block = 0u; block < 200u; ++block) {
    auto silence = std::vector<float>(512u, 0.0F);
    if (!check(source.pipeline->process(silence, 4, 128, block * 128.0 / 48000.0) == pipetune::ProcessStatus::ok,
               "FIR impulse preparation must process silence")) return false;
  }
  for (auto block = 0u; block < 64u; ++block) {
    auto impulse = std::vector<float>(512u, 0.0F);
    if (block == 0u) { impulse[0] = 1.0F; impulse[128] = -0.5F; }
    if (!check(source.pipeline->process(impulse, 4, 128, (200u + block) * 128.0 / 48000.0) == pipetune::ProcessStatus::ok,
               "FIR impulse must process")) return false;
    for (auto frame = 0u; frame < 128u; ++frame) {
      const auto expected = block * 128u + frame == 4224u ? 1.0F : 0.0F;
      if (!check(approximately(impulse[frame] + impulse[256u + frame], expected, 1.0e-4F) &&
                 approximately(impulse[128u + frame] + impulse[384u + frame], expected * -0.5F, 1.0e-4F),
                 "linear FIR bands must reconstruct the input impulse at the reported delay")) return false;
    }
  }
  return true;
}

static bool testTubeSimulator25Models(const std::filesystem::path &directory) {
  struct TubeModelCase {
    std::string_view name;
    std::string_view parameters;
  };
  static constexpr std::array cases = {
      TubeModelCase{"6l6gc", R"json({"os":"Power","pt":"6L6GC"})json"},
      TubeModelCase{"kt88", R"json({"os":"Power","pt":"KT88"})json"},
      TubeModelCase{
          "300b",
          R"json({"tp":"Bypass","os":"SingleEnded","sd":"300B"})json"},
      TubeModelCase{
          "2a3",
          R"json({"os":"SingleEnded","sd":"2A3","sb":350,"sr":900,"sp":"5.0"})json"}};

  for (const auto &testCase : cases) {
    const auto preset =
        "{\"pipeline\":[{\"name\":\"Tube Simulator\",\"enabled\":true,"
        "\"parameters\":" +
        std::string(testCase.parameters) + "}]}";
    const auto path = writePreset(
        directory,
        "tube-simulator-" + std::string(testCase.name) +
            ".effetune_preset",
        preset);
    const auto result = pipetune::loadDspPipeline(
        path,
        {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
    if (!check(result.pipeline != nullptr, result.error) ||
        !check(result.pipeline->activePluginCount() == 1,
               "every EffeTune 2.5 Tube Simulator model must become active")) {
      return false;
    }
  }
  return true;
}

static bool testCassetteFlutterRange(const std::filesystem::path &directory) {
  auto previous = std::vector<float>{};
  for (const auto amount : {1, 3}) {
    const auto path = writePreset(directory, "flutter.effetune_preset",
        R"([{"nm":"Cassette Artifacts","wf":)" + std::to_string(amount) + "}]");
    const auto result = pipetune::loadDspPipeline(path, {48000, 2, 256});
    if (!check(result.pipeline != nullptr, result.error)) return false;
    auto output = std::vector<float>{};
    for (auto block = 0; block < 32; ++block) {
      auto audio = std::array<float, 512>{};
      for (auto i = 0; i < 256; ++i)
        audio[i] = audio[i + 256] = 0.2F * std::sin((block * 256 + i) * 0.1F);
      if (!check(result.pipeline->process(audio, 2, 256, block * 256 / 48000.0) == pipetune::ProcessStatus::ok,
                 "Cassette must render the selected wow/flutter depth")) return false;
      output.insert(output.end(), audio.begin(), audio.end());
    }
    if (!previous.empty() && !check(output != previous, "3% flutter must sound different from 1%")) return false;
    previous = std::move(output);
  }
  return true;
}

static bool testTubeSimulatorLatency(const std::filesystem::path &directory) {
  const auto path = writePreset(
      directory, "tube-simulator.effetune_preset",
      R"json({"pipeline":[{"name":"Tube Simulator","enabled":true,"parameters":{}}]})json");
  const auto result = pipetune::loadDspPipeline(
      path,
      {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  return check(result.pipeline != nullptr, result.error) &&
         check(result.pipeline->activePluginCount() == 1,
               "Tube Simulator must become active at 48 kHz") &&
         check(result.pipeline->latencyFrames() == 64,
               "Tube Simulator must report its 64-frame processing latency");
}

static bool testChannelLatencyCompensation(
    const std::filesystem::path &directory) {
  static constexpr auto frameCount = std::uint32_t{128};
  const auto path = writePreset(
      directory, "channel-latency-compensation.effetune_preset",
      R"json({"pipeline":[{"name":"Tube Simulator","enabled":true,"channel":"L","parameters":{}}]})json");
  const auto result = pipetune::loadDspPipeline(
      path,
      {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = frameCount});
  if (!check(result.pipeline != nullptr, result.error) ||
      !check(result.pipeline->latencyFrames() == 64,
             "channel-routed Tube Simulator must report pipeline latency")) {
    return false;
  }

  auto samples = std::vector<float>(2u * frameCount, 0.0F);
  samples[frameCount] = 1.0F;
  if (!check(result.pipeline->process(samples, 2u, frameCount, 0.0) ==
                 pipetune::ProcessStatus::ok,
             "channel-latency compensation pipeline must process audio")) {
    return false;
  }
  return check(approximately(samples[frameCount], 0.0F),
               "the zero-latency channel must not precede the DSP channel") &&
         check(approximately(samples[frameCount + 64u], 1.0F),
               "the zero-latency channel must align with pipeline latency");
}

static bool channelsApproximatelyEqual(std::span<const float> samples,
                                       std::uint32_t firstChannel,
                                       std::uint32_t secondChannel,
                                       std::uint32_t frameCount) {
  const auto firstOffset = static_cast<std::size_t>(firstChannel) * frameCount;
  const auto secondOffset = static_cast<std::size_t>(secondChannel) * frameCount;
  for (auto frame = std::uint32_t{0}; frame < frameCount; ++frame) {
    if (!approximately(samples[firstOffset + frame],
                       samples[secondOffset + frame], 2.0e-5F)) {
      return false;
    }
  }
  return true;
}

static bool testBalanceChannelPairs(const std::filesystem::path &directory) {
  static constexpr auto frameCount = std::uint32_t{512};
  const auto run = [&](std::string_view filename, std::string_view plugin,
                       std::string_view parameters) {
    const auto path = writePreset(
        directory, filename,
        "{\"pipeline\":[{\"name\":\"" + std::string(plugin) +
            "\",\"enabled\":true,\"channel\":\"A\",\"parameters\":" +
            std::string(parameters) + "}]}");
    const auto result = pipetune::loadDspPipeline(
        path,
        {.sampleRate = 48000.0F, .maxChannels = 4, .maxFrames = frameCount});
    if (!check(result.pipeline != nullptr, result.error)) {
      return false;
    }
    auto samples = std::vector<float>(4u * frameCount);
    for (auto channel = std::uint32_t{0}; channel < 4u; ++channel) {
      for (auto frame = std::uint32_t{0}; frame < frameCount; ++frame) {
        samples[static_cast<std::size_t>(channel) * frameCount + frame] =
            static_cast<float>(static_cast<int>(frame % 29u) - 14) * 0.025F;
      }
    }
    if (!check(result.pipeline->process(samples, 4u, frameCount, 0.0) ==
                   pipetune::ProcessStatus::ok,
               "balance DSP must process four-channel audio")) {
      return false;
    }
    return check(channelsApproximatelyEqual(samples, 0u, 2u, frameCount) &&
                     channelsApproximatelyEqual(samples, 1u, 3u, frameCount) &&
                     !channelsApproximatelyEqual(samples, 0u, 1u, frameCount),
                 "balance DSP must affect and apply the same rule to every "
                 "channel pair");
  };

  return run("stereo-balance-pairs.effetune_preset", "Stereo Balance",
             R"json({"bl":0.5})json") &&
         run("multiband-balance-pairs.effetune_preset", "Multiband Balance",
             R"json({"bands":[{"balance":100},{"balance":100},{"balance":100},{"balance":100},{"balance":100}]})json");
}

static bool testRawLegacyPipeline(const std::filesystem::path &directory) {
  const auto path = writePreset(
      directory, "raw-legacy.effetune_preset",
      R"json([{"nm":"Volume","en":true,"vl":6,"ch":"A"}])json");
  const auto result =
      pipetune::loadDspPipeline(path, {.sampleRate = 96000.0F, .maxChannels = 1, .maxFrames = 32});
  if (!check(result.pipeline != nullptr, result.error)) {
    return false;
  }
  auto samples = std::vector<float>{0.25F};
  if (!check(result.pipeline->process(samples, 1, 1, 2.0) == pipetune::ProcessStatus::ok,
             "raw legacy pipeline processing failed")) {
    return false;
  }
  return check(approximately(samples[0], 0.25F * std::pow(10.0F, 6.0F / 20.0F)),
               "raw legacy pipeline parameters must be applied");
}

static bool testRejectedInputs(const std::filesystem::path &directory) {
  const auto wrongExtension =
      writePreset(directory, "wrong.effetune-preset", R"json({"pipeline":[]})json");
  const auto wrongResult = pipetune::loadDspPipeline(
      wrongExtension, {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  if (!check(wrongResult.pipeline == nullptr,
             "the unrequested .effetune-preset extension must be rejected")) {
    return false;
  }

  const auto badBus = writePreset(
      directory, "bad-bus.effetune_preset",
      R"json({"pipeline":[{"name":"Volume","enabled":true,"parameters":{},"inputBus":5}]})json");
  const auto badBusResult =
      pipetune::loadDspPipeline(badBus, {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  if (!check(badBusResult.pipeline == nullptr, "an active DSP with an invalid bus must fail")) {
    return false;
  }

  const auto malformed =
      writePreset(directory, "malformed.effetune_preset", R"json({"pipeline":[)json");
  const auto malformedResult = pipetune::loadDspPipeline(
      malformed, {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  if (!check(malformedResult.pipeline == nullptr, "malformed JSON must fail")) {
    return false;
  }

  const auto valid =
      writePreset(directory, "valid.effetune_preset", R"json({"pipeline":[]})json");
  const auto invalidRate =
      pipetune::loadDspPipeline(valid, {.sampleRate = 31999.0F, .maxChannels = 2, .maxFrames = 64});
  const auto invalidChannels =
      pipetune::loadDspPipeline(valid, {.sampleRate = 48000.0F, .maxChannels = 17, .maxFrames = 64});
  return check(invalidRate.pipeline == nullptr, "sample rates below 32 kHz must fail") &&
         check(invalidChannels.pipeline == nullptr, "more than sixteen channels must fail");
}

static bool testRuntimeBounds(const std::filesystem::path &directory) {
  const auto path =
      writePreset(directory, "bounds.effetune_preset", R"json({"pipeline":[]})json");
  const auto result =
      pipetune::loadDspPipeline(path, {.sampleRate = 384000.0F, .maxChannels = 16, .maxFrames = 32});
  if (!check(result.pipeline != nullptr, result.error)) {
    return false;
  }
  auto samples = std::vector<float>(64, 0.25F);
  if (!check(result.pipeline->sampleRate() == 384000.0F,
             "pipeline must report its prepared sample rate") ||
      !check(result.pipeline->process(samples, 16, 4, 0.0) == pipetune::ProcessStatus::ok,
             "maximum supported channel/rate configuration must process") ||
      !check(std::ranges::all_of(samples, [](float value) { return value == 0.25F; }),
             "an empty pipeline must be transparent")) {
    return false;
  }
  auto oversized = std::vector<float>(16u * 33u, 0.25F);
  return check(result.pipeline->process(oversized, 16, 33, 0.0) ==
                   pipetune::ProcessStatus::invalidBuffer,
               "processing beyond the prepared frame count must fail safely");
}

static bool testEffeTune27Multichannel(
    const std::filesystem::path &directory) {
  constexpr auto channelCount = std::uint32_t{16};
  constexpr auto frameCount = std::uint32_t{32};
  const auto routedPath = writePreset(
      directory, "effetune-2.7-routes.effetune_preset",
      R"json({"pipeline":[
        {"name":"Polarity Inversion","enabled":true,"parameters":{},"channel":"9"},
        {"name":"Polarity Inversion","enabled":true,"parameters":{},"channel":"1516"}
      ]})json");
  const auto routed = pipetune::loadDspPipeline(
      routedPath,
      {.sampleRate = 48000.0F,
       .maxChannels = channelCount,
       .maxFrames = frameCount});
  if (!check(routed.pipeline != nullptr, routed.error)) {
    return false;
  }
  auto routedSamples =
      std::vector<float>(channelCount * frameCount, 1.0F);
  if (!check(routed.pipeline->process(routedSamples, channelCount, frameCount,
                                      0.0) ==
                 pipetune::ProcessStatus::ok,
             "EffeTune 2.7 channel selections must process")) {
    return false;
  }
  for (auto channel = std::uint32_t{0}; channel < channelCount; ++channel) {
    const auto expected = channel == 8u || channel >= 14u ? -1.0F : 1.0F;
    const auto samples = std::span<const float>(routedSamples).subspan(
        channel * frameCount, frameCount);
    if (!check(std::ranges::all_of(samples, [expected](float sample) {
                 return sample == expected;
               }),
               "EffeTune 2.7 must route channels 9 and 15/16")) {
      return false;
    }
  }

  const auto panelPath = writePreset(
      directory, "effetune-2.7-panel.effetune_preset",
      R"json({"pipeline":[{"name":"MultiChannel Panel","enabled":true,"parameters":{
        "p":[true,false],
        "m":[false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,true]
      },"channel":"A"}]})json");
  const auto panel = pipetune::loadDspPipeline(
      panelPath,
      {.sampleRate = 48000.0F,
       .maxChannels = channelCount,
       .maxFrames = frameCount});
  if (!check(panel.pipeline != nullptr, panel.error)) {
    return false;
  }
  auto panelSamples = std::vector<float>(channelCount * frameCount, 1.0F);
  if (!check(panel.pipeline->process(panelSamples, channelCount, frameCount,
                                     0.0) ==
                 pipetune::ProcessStatus::ok,
             "EffeTune 2.7 Multi Channel Panel must process 16 channels")) {
    return false;
  }
  for (auto channel = std::uint32_t{0}; channel < channelCount; ++channel) {
    const auto expected = channel == 15u ? 0.0F : channel == 0u ? -1.0F : 1.0F;
    const auto samples = std::span<const float>(panelSamples).subspan(
        channel * frameCount, frameCount);
    if (!check(std::ranges::all_of(samples, [expected](float sample) {
                 return sample == expected;
               }),
               "MultiChannel Panel must invert only channel 1 and mute channel 16")) {
      return false;
    }
  }

  const auto matrixPath = writePreset(
      directory, "effetune-2.7-matrix.effetune_preset",
      R"json({"pipeline":[{"name":"Matrix","enabled":true,"parameters":{"mx":"f0"},"channel":"A"}]})json");
  const auto matrix = pipetune::loadDspPipeline(
      matrixPath,
      {.sampleRate = 48000.0F,
       .maxChannels = channelCount,
       .maxFrames = frameCount});
  if (!check(matrix.pipeline != nullptr, matrix.error)) {
    return false;
  }
  auto matrixSamples = std::vector<float>(channelCount * frameCount, 0.0F);
  std::fill(matrixSamples.begin() + 15u * frameCount, matrixSamples.end(),
            0.25F);
  if (!check(matrix.pipeline->process(matrixSamples, channelCount, frameCount,
                                      0.0) ==
                 pipetune::ProcessStatus::ok,
             "EffeTune 2.7 Matrix must process hexadecimal routes")) {
    return false;
  }
  for (auto channel = std::uint32_t{0}; channel < channelCount; ++channel) {
    const auto expected = channel == 0u ? 0.25F : 0.0F;
    const auto samples = std::span<const float>(matrixSamples).subspan(
        channel * frameCount, frameCount);
    if (!check(std::ranges::all_of(samples, [expected](float sample) {
                 return sample == expected;
               }),
               "Matrix route f0 must send channel 16 to channel 1")) {
      return false;
    }
  }
  return true;
}

static bool testVisualizationPresets(const std::filesystem::path &directory) {
  for (const auto count : {1u, 100u}) {
    auto chroma = std::string{};
    for (auto index = 0u; index < count; ++index) {
      if (index != 0u) chroma += ',';
      chroma += R"({"name":"Chroma Spiral","parameters":{"invalid":{}},"inputBus":0,"outputBus":1})";
    }
    const auto path = writePreset(directory, "chroma.effetune_preset", "{\"pipeline\":[" + chroma + "]}");
    auto result = pipetune::loadDspPipeline(path, {48000.0F, 2u, 64u});
    if (!check(result.pipeline != nullptr, result.error) ||
        !check(result.warnings.empty() && result.pipeline->activePluginCount() == 0u &&
                   result.pipeline->latencyFrames() == 0u, "Chroma Spiral must be omitted before the node limit")) return false;
    auto audio = std::vector<float>{0.1F, -0.2F, 0.3F, -0.4F};
    const auto original = audio;
    if (!check(result.pipeline->process(audio, 2, 2, 0.0) == pipetune::ProcessStatus::ok && audio == original,
               "standalone Chroma Spiral must preserve PCM without bus copies")) return false;
  }
  const auto visualizers = std::array{
      "Level Meter", "Oscilloscope", "Spectrogram", "Spectrum Analyzer", "Stereo Meter", "Note Spectrogram", "Pitch Meter", "Chroma Spiral", "Analog Meter"};
  auto nodes = std::string{};
  for (auto index = 0u; index < 100u; ++index) {
    if (!nodes.empty()) nodes += ',';
    const auto name = std::string_view(visualizers[index % visualizers.size()]);
    const auto parameters = name == "Analog Meter" ?
        R"({"md":"Custom","de":"True Peak","nr":3000,"os":25})" :
        name == "Note Spectrogram" ? R"({"te":true,"ck":true})" :
        name == "Stereo Meter" ? R"({"dc":250})" :
        name == "Oscilloscope" ? R"({"dt":10})" :
        R"({"mn":{},"cl":"Normal","hq":true})";
    nodes += "{\"name\":\"" + std::string(name) + "\",\"parameters\":" + parameters +
        ",\"inputBus\":0,\"outputBus\":1}";
  }
  const auto only = writePreset(directory, "visualizers.effetune_preset",
                                "{\"pipeline\":[" + nodes + "]}");
  auto loaded = pipetune::loadDspPipeline(
      only, {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  if (!check(loaded.pipeline != nullptr, loaded.error) ||
      !check(loaded.warnings.empty(), "visualizers must not produce warnings") ||
      !check(loaded.pipeline->activePluginCount() == 0 &&
                 loaded.pipeline->latencyFrames() == 0 &&
                 loaded.pipeline->presetEntries().size() == 100 &&
                 std::ranges::all_of(loaded.pipeline->presetEntries(), [](const auto &entry) {
                   return entry.state == pipetune::PresetEntryState::ignored;
                 }),
             "visualizers must not consume processing nodes or add latency")) {
    return false;
  }
  auto samples = std::vector<float>{0.5F, -0.25F, 0.125F, -0.5F};
  const auto original = samples;
  if (!check(loaded.pipeline->process(samples, 2, 2, 0.0) == pipetune::ProcessStatus::ok &&
                 samples == original,
             "a visualization-only preset must pass audio without copying other buses")) {
    return false;
  }

  const auto effects = std::string(R"json(
    {"name":"Compressor","parameters":{}},
    {"name":"Auto Leveler","parameters":{}},
    {"name":"Transient Shaper","parameters":{}},
    {"name":"Multiband Transient","parameters":{}},
    {"name":"Power Amp Sag","parameters":{}},
    {"name":"Tonal Balance EQ","parameters":{"am":0}},
    {"name":"Rhythm Analyzer","parameters":{"ck":false}},
    {"name":"Volume","parameters":{"vl":-6}},
    {"name":"Volume","parameters":{"vl":-12},"inputBus":1,"outputBus":0}
  )json");
  const auto sections = std::string(R"json(
    {"name":"Section","enabled":false},
    {"name":"Mute"},
    {"name":"Section","enabled":true},
  )json");
  const auto mixed = writePreset(directory, "mixed-visualizers.effetune_preset",
      "{\"pipeline\":[" + sections + nodes + "," + effects + "]}");
  const auto reference = writePreset(directory, "audio-effects.effetune_preset",
      "{\"pipeline\":[" + sections + effects + "]}");
  auto actual = pipetune::loadDspPipeline(
      mixed, {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  auto expected = pipetune::loadDspPipeline(
      reference, {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  if (!check(actual.pipeline != nullptr, actual.error) ||
      !check(expected.pipeline != nullptr, expected.error) ||
      !check(actual.warnings.empty() && actual.pipeline->activePluginCount() == 9,
             "audio processors with meters must remain active")) {
    return false;
  }
  std::filesystem::remove(mixed);
  const auto backends = pipetune::discoverDspBackends();
  for (const auto rate : {48000.0F, 96000.0F}) {
    const auto backend = rate == 96000.0F && backends.simd.backend != nullptr
        ? backends.simd.backend : backends.scalar.backend;
    actual = pipetune::rebuildDspPipeline(*actual.pipeline,
        {.sampleRate = rate, .maxChannels = 2, .maxFrames = 64}, backend);
    expected = pipetune::rebuildDspPipeline(*expected.pipeline,
        {.sampleRate = rate, .maxChannels = 2, .maxFrames = 64}, backend);
    if (!check(actual.pipeline != nullptr, actual.error) ||
        !check(expected.pipeline != nullptr, expected.error) ||
        !check(actual.warnings.empty() && actual.pipeline->activePluginCount() == 9 &&
                   actual.pipeline->latencyFrames() == expected.pipeline->latencyFrames(),
               "rebuild must preserve only the audio processors")) {
      return false;
    }
    for (auto block = 0u; block < 100u; ++block) {
      auto input = std::vector<float>(128);
      for (auto index = 0u; index < input.size(); ++index) {
        input[index] = 0.2F * std::sin(static_cast<float>(block * 64u + index) * 0.1F);
      }
      auto referenceAudio = input;
      const auto time = static_cast<double>(block * 64u) / rate;
      if (!check(actual.pipeline->process(input, 2, 64, time) == pipetune::ProcessStatus::ok &&
                     expected.pipeline->process(referenceAudio, 2, 64, time) == pipetune::ProcessStatus::ok &&
                     input == referenceAudio,
                 "mixed presets must render exactly like their audio-processing nodes")) {
        return false;
      }
    }
  }
  return true;
}

static bool testSpatialMapper(const std::filesystem::path &directory) {
  struct SpatialCase {
    float rate;
    std::uint32_t channels;
    std::string_view bands;
    std::string_view selection;
    bool mapped;
    bool transfer;
    std::uint32_t latency;
  };
  const auto cases = std::array{
      SpatialCase{44100, 1, "8", "All", false, false, 2560},
      SpatialCase{48000, 2, "16", "", false, false, 2560},
      SpatialCase{96000, 6, "24", "All", false, false, 5120},
      SpatialCase{192000, 12, "32", "All", false, false, 10240},
      SpatialCase{384000, 16, "48", "All", false, false, 20480},
      SpatialCase{48000, 6, "24", "All", true, false, 2560},
      SpatialCase{48000, 12, "48", "All", true, false, 2560},
      SpatialCase{48000, 16, "8", "All", true, false, 2560},
      SpatialCase{48000, 6, "16", "34", false, false, 2560},
      SpatialCase{48000, 6, "32", "3", false, false, 2560},
      SpatialCase{48000, 6, "24", "All", false, true, 2560}};
  const auto discovered = pipetune::discoverDspBackends();
  auto backends = std::vector<std::shared_ptr<const pipetune::DspBackend>>{
      discovered.scalar.backend};
  for (const auto &variant : discovered.simdVariants)
    if (variant.backend != nullptr) backends.push_back(variant.backend);
  for (const auto &backend : backends) {
    for (const auto &testCase : cases) {
      auto matrix = std::string{};
      if (testCase.mapped) {
        // Route all three components identically: their sum must reproduce
        // the input with the requested polarity and gain, independent of the split.
        for (auto i = 0u; i < 256u; ++i) {
          if (i != 0) matrix += ',';
          matrix += i == (testCase.channels - 1u) * 16u ? "-0.5" : "0";
        }
      }
      const auto matrices = testCase.mapped ?
          ",\"ep\":false,\"dm\":[" + matrix + "],\"fm\":[" + matrix +
          "],\"rm\":[" + matrix + "]" : "";
      const auto routing = testCase.transfer ? ",\"inputBus\":0,\"outputBus\":1" : "";
      const auto returnNode = testCase.transfer ?
          ",{\"name\":\"Volume\",\"channel\":\"All\",\"inputBus\":1,\"outputBus\":0}" : "";
      const auto path = writePreset(directory, "spatial.effetune_preset",
          "{\"pipeline\":[{\"name\":\"Spatial Mapper\",\"channel\":\"" +
          std::string(testCase.selection) + "\",\"parameters\":{\"ic\":" + std::string(testCase.mapped ? "2" : "16") + ",\"bd\":\"" +
          std::string(testCase.bands) + "\"" + matrices + "}" + routing + "}" + returnNode + "]}");
      auto loaded = pipetune::loadDspPipeline(path,
          {.sampleRate = testCase.rate, .maxChannels = testCase.channels, .maxFrames = 257}, backend);
      if (!check(loaded.pipeline != nullptr, loaded.error) ||
          !check(loaded.warnings.empty() && loaded.pipeline->latencyFrames() == testCase.latency,
                 "Spatial Mapper must report sample-rate-dependent latency")) return false;
      const auto frames = testCase.latency + 4099u;
      for (auto start = 0u; start < frames;) {
        const auto count = std::min(257u, frames - start);
        auto samples = std::vector<float>(std::size_t{testCase.channels} * count);
        for (auto ch = 0u; ch < testCase.channels; ++ch)
          for (auto i = 0u; i < count; ++i)
            samples[ch * count + i] = start + i == 173u ? (ch + 1u) * 0.01F : 0.0F;
        if (!check(loaded.pipeline->process(samples, testCase.channels, count,
                    static_cast<double>(start) / testCase.rate) == pipetune::ProcessStatus::ok,
                   "Spatial Mapper must process complete and partial blocks")) return false;
        for (auto ch = 0u; ch < testCase.channels; ++ch) {
          auto gain = (ch + 1u) * 0.01F;
          if (testCase.mapped) {
            if (ch < 2u) gain = 0.0F;
            if (ch == testCase.channels - 1u) gain = -0.005F;
          }
          if (testCase.transfer) gain *= 2.0F;
          for (auto i = 0u; i < count; ++i) {
            const auto expected = start + i == testCase.latency + 173u ? gain : 0.0F;
            if (!check(approximately(samples[ch * count + i], expected, 3.0e-5F),
                       "Spatial Mapper PCM routing, polarity, silence or delay differs")) return false;
          }
        }
        start += count;
      }
      const auto nextRate = testCase.rate == 48000.0F ? 96000.0F : 48000.0F;
      auto rebuilt = pipetune::rebuildDspPipeline(*loaded.pipeline,
          {.sampleRate = nextRate, .maxChannels = testCase.channels, .maxFrames = 257}, backend);
      if (!check(rebuilt.pipeline != nullptr, rebuilt.error) ||
          !check(rebuilt.pipeline->latencyFrames() == (nextRate == 48000.0F ? 2560u : 5120u),
                 "Spatial Mapper rebuild must refresh its latency")) return false;
    }
  }
  return true;
}

static bool testTvAudioSimulator(const std::filesystem::path &directory) {
  const auto rates = std::array{44100.0F, 48000.0F, 88200.0F, 96000.0F,
                                176400.0F, 192000.0F, 352800.0F, 384000.0F};
  const auto standards = std::array{"M/EIA-J", "M/BTSC", "M/A2", "B/G A2",
                                   "B/G NICAM", "I NICAM", "D/K Mono", "L AM"};
  const auto backends = pipetune::discoverDspBackends();
  for (auto i = std::size_t{0}; i < rates.size(); ++i) {
    const auto path = writePreset(directory, "tv.effetune_preset",
        "{\"pipeline\":[{\"name\":\"TV Audio Simulator\",\"parameters\":{\"ss\":\"" +
        std::string(standards[i]) + "\",\"tx\":\"" + (i % 2 == 0 ? "Dual" : "Mono") +
        "\",\"sm\":\"" + (i % 2 == 0 ? "Sub" : "Main") + "\"},\"channel\":\"All\"}]}");
    auto loaded = pipetune::loadDspPipeline(path,
        {.sampleRate = rates[i], .maxChannels = 2, .maxFrames = 127});
    if (!check(loaded.pipeline != nullptr, loaded.error) ||
        !check(loaded.warnings.empty() && loaded.pipeline->activePluginCount() == 1,
               "TV Audio Simulator must load every supported rate and standard")) return false;
    const auto latency = loaded.pipeline->latencyFrames();
    if (!check(latency > 0, "TV Audio Simulator must expose its conversion latency")) return false;
    auto energy = 0.0;
    for (auto block = 0u; block < 64u; ++block) {
      auto audio = std::vector<float>(254);
      for (auto j = 0u; j < audio.size(); ++j)
        audio[j] = 0.1F * std::sin(static_cast<float>(block * 127u + j) * 0.05F);
      if (!check(loaded.pipeline->process(audio, 2, 127,
                  static_cast<double>(block * 127u) / rates[i]) == pipetune::ProcessStatus::ok,
                 "TV Audio Simulator must process its supported rates")) return false;
      for (const double value : audio) energy += value * value;
    }
    if (!check(std::isfinite(energy) && energy > 0.001,
               "TV Audio Simulator standards must produce finite nonzero audio")) return false;
    const auto backend = backends.simd.backend != nullptr ? backends.simd.backend : backends.scalar.backend;
    const auto rebuilt = pipetune::rebuildDspPipeline(*loaded.pipeline,
        {.sampleRate = rates[i], .maxChannels = 2, .maxFrames = 127}, backend);
    if (!check(rebuilt.pipeline != nullptr, rebuilt.error) ||
        !check(rebuilt.pipeline->latencyFrames() == latency,
               "TV Audio Simulator backend rebuild must preserve latency")) return false;
    const auto rejected = pipetune::rebuildDspPipeline(*loaded.pipeline,
        {.sampleRate = 32000.0F, .maxChannels = 2, .maxFrames = 127});
    if (!check(rejected.pipeline == nullptr && !rejected.error.empty() && rejected.warnings.empty(),
               "unsupported TV rates must fail instead of silently omitting the effect") ||
        !check(loaded.pipeline->sampleRate() == rates[i],
               "failed TV rebuild must preserve the original pipeline")) return false;
  }
  // Mix zero keeps the dry path's delay. A pair selection also compensates
  // untouched channels; All delegates the extra-channel behavior to the kernel.
  for (const auto selection : {"All", "34", "3"}) {
    const auto path = writePreset(directory, "tv-dry.effetune_preset",
        "{\"pipeline\":[{\"name\":\"TV Audio Simulator\",\"parameters\":{\"mx\":0},\"channel\":\"" +
        std::string(selection) + "\"}]}");
    auto loaded = pipetune::loadDspPipeline(path,
        {.sampleRate = 48000.0F, .maxChannels = 6, .maxFrames = 128});
    if (!check(loaded.pipeline != nullptr, loaded.error)) return false;
    const auto latency = loaded.pipeline->latencyFrames();
    for (auto start = 0u; start < latency + 256u; start += 128u) {
      auto audio = std::vector<float>(6u * 128u, 0.0F);
      if (start == 0) for (auto ch = 0u; ch < 6; ++ch) audio[ch * 128u + 11] = 0.1F;
      if (!check(loaded.pipeline->process(audio, 6, 128, static_cast<double>(start) / 48000.0) ==
                     pipetune::ProcessStatus::ok, "TV dry-path routing failed")) return false;
      for (auto ch = 0u; ch < 6; ++ch) {
        const auto delay = std::string_view(selection) == "All" && ch >= 2u ? 0u : latency;
        for (auto frame = 0u; frame < 128; ++frame)
          if (!check(approximately(audio[ch * 128u + frame], start + frame == delay + 11u ? 0.1F : 0.0F),
                     "TV dry-path and extra-channel latency must match the selected route")) return false;
      }
    }
  }
  return true;
}

static bool testEffeTune210Pipeline(const std::filesystem::path &directory) {
  for (const auto name : {"Spatial Mapper", "TV Audio Simulator"}) {
    const auto path = writePreset(directory, "effetune-2.10.effetune_preset",
        "{\"pipeline\":[{\"name\":\"" + std::string(name) + "\"}]}");
    auto loaded = pipetune::loadDspPipeline(
        path, {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 128});
    if (!check(loaded.pipeline != nullptr, loaded.error) ||
        !check(loaded.warnings.empty() && loaded.pipeline->activePluginCount() == 1,
               "EffeTune 2.10 audio processors must execute without warnings") ||
        !check(loaded.pipeline->latencyFrames() > 0,
               "EffeTune 2.10 audio processors must report their latency")) return false;
    auto energy = 0.0;
    for (auto block = 0u; block < 64u; ++block) {
      auto samples = std::vector<float>(256);
      for (auto i = 0u; i < samples.size(); ++i)
        samples[i] = 0.2F * std::sin(static_cast<float>(block * 128u + i) * 0.1F);
      if (!check(loaded.pipeline->process(samples, 2, 128,
                  static_cast<double>(block * 128u) / 48000.0) == pipetune::ProcessStatus::ok,
                 "EffeTune 2.10 preset processing failed")) return false;
      for (const double sample : samples) energy += sample * sample;
    }
    if (!check(std::isfinite(energy) && energy > 0.01,
               "EffeTune 2.10 processors must render finite audible output")) return false;
  }
  return true;
}

static bool testEffeTune211Processor(const std::filesystem::path &directory,
                                    std::string_view name) {
  const auto attack = name == "Attack Tonal Balance";
  const auto path = writePreset(directory, "effetune-2.11.effetune_preset",
      "{\"pipeline\":[{\"name\":\"" + std::string(name) + "\",\"channel\":\"All\"}]}");
  auto loaded = pipetune::loadDspPipeline(path,
      {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 127});
  if (!check(loaded.pipeline != nullptr, loaded.error) ||
      !check(loaded.warnings.empty() && loaded.pipeline->activePluginCount() == 1,
             std::string(name) + " must execute without warnings") ||
      !check(loaded.pipeline->latencyFrames() == (attack ? 5120u : 0u),
             std::string(name) + " must report the documented latency")) return false;

  auto energy = 0.0;
  auto difference = 0.0;
  // Render past the analysis delay with an irregular final block. Compare the
  // neutral Attack output with delayed input, not just its silent prefix.
  for (auto start = 0u; start < 24000u;) {
    const auto count = std::min(127u, 24000u - start);
    auto audio = std::vector<float>(2u * count);
    for (auto ch = 0u; ch < 2u; ++ch)
      for (auto i = 0u; i < count; ++i)
        audio[ch * count + i] = 0.2F * std::sin(
            2.0 * std::numbers::pi * 100.0 * (start + i) / 48000.0);
    const auto input = audio;
    if (!check(loaded.pipeline->process(audio, 2, count, start / 48000.0) ==
                   pipetune::ProcessStatus::ok, "EffeTune 2.11 PCM processing failed")) return false;
    for (auto ch = 0u; ch < 2u; ++ch) {
      for (auto i = 0u; i < count; ++i) {
        const double value = audio[ch * count + i];
        energy += value * value;
        difference += std::abs(value - input[ch * count + i]);
        if (attack) {
          const auto frame = static_cast<int>(start + i) - 5120;
          const auto expected = frame < 0 ? 0.0 : 0.2 * std::sin(
              2.0 * std::numbers::pi * 100.0 * frame / 48000.0);
          if (!check(approximately(value, expected, 2.0e-5F),
                     "neutral Attack Tonal Balance must reproduce the delayed input")) return false;
        }
      }
    }
    start += count;
  }
  return check(std::isfinite(energy) && energy > 1.0,
               "new processors must produce finite audible output after their latency") &&
         check(attack || difference > 1.0,
               "Bass Extender must add generated bass to the input");
}

static bool testBassExtenderProcessingWidth(const std::filesystem::path &directory) {
  for (const auto channels : {3u, 4u, 16u}) {
    const auto path = writePreset(directory, "bass-width.effetune_preset",
        R"json({"pipeline":[{"name":"Bass Extender","channel":"All"}]})json");
    const auto loaded = pipetune::loadDspPipeline(path,
        {.sampleRate = 48000.0F, .maxChannels = channels, .maxFrames = 64});
    if (!check(loaded.pipeline == nullptr && loaded.warnings.empty() &&
                   loaded.error.find("Bass Extender") != std::string::npos &&
                   loaded.error.find("one or two") != std::string::npos,
               "Bass Extender must reject processing widths above two with a named error")) return false;
  }
  return true;
}

static bool testEffeTune212Processors(const std::filesystem::path &directory) {
  auto passed = true;
  for (const auto name : {"Tonal Balance EQ", "Rhythm Analyzer"}) {
    const auto path = writePreset(directory, "effetune-2.12.effetune_preset",
        "{\"pipeline\":[{\"name\":\"" + std::string(name) +
        "\",\"channel\":\"All\",\"parameters\":{\"am\":0,\"ck\":false}}]}");
    auto loaded = pipetune::loadDspPipeline(path, {48000, 2, 127});
    if (!check(loaded.pipeline != nullptr, loaded.error) ||
        !check(loaded.warnings.empty() && loaded.pipeline->activePluginCount() == 1,
               std::string(name) + " must execute without warnings")) {
      passed = false;
      continue;
    }
    if (!check(loaded.pipeline->latencyFrames() == 0,
               std::string(name) + " must not add pipeline latency")) passed = false;
    for (auto start = 0u; start < 1021u;) {
      const auto count = std::min(127u, 1021u - start);
      auto audio = std::vector<float>(2u * count, 0.125F);
      if (!check(loaded.pipeline->process(audio, 2, count, start / 48000.0) ==
                     pipetune::ProcessStatus::ok &&
                     std::ranges::all_of(audio, [](float value) {
                       return approximately(value, 0.125F);
                     }), "neutral EffeTune 2.12 settings must preserve PCM")) passed = false;
      start += count;
    }
  }
  return passed;
}

static bool testAnalogMeter(const std::filesystem::path &directory) {
  for (const auto mode : {"VU", "PPM", "RMS", "Sample Peak", "True Peak", "Loudness", "Custom"}) {
    const auto parameters = std::string("\"md\":\"") + mode + "\"" +
        (std::string_view(mode) == "Custom" ? ",\"de\":\"True Peak\",\"nr\":3000,\"os\":25" : "");
    const auto path = writePreset(directory, "analog-meter.effetune_preset",
        "{\"pipeline\":[{\"name\":\"Analog Meter\",\"inputBus\":1,\"outputBus\":0,"
        "\"parameters\":{" + parameters + "}}]}");
    auto loaded = pipetune::loadDspPipeline(path, {48000, 2, 64});
    if (!check(loaded.pipeline != nullptr, loaded.error) ||
        !check(loaded.warnings.empty() && loaded.pipeline->activePluginCount() == 0 &&
                   loaded.pipeline->latencyFrames() == 0,
               "Analog Meter must be ignored without warnings in every mode")) return false;
    auto audio = std::vector<float>{0.1F, -0.2F, 0.3F, -0.4F};
    const auto original = audio;
    if (!check(loaded.pipeline->process(audio, 2, 2, 0.0) == pipetune::ProcessStatus::ok &&
                   audio == original && loaded.pipeline->presetEntries().size() == 1 &&
                   loaded.pipeline->presetEntries()[0].state == pipetune::PresetEntryState::ignored,
               "Analog Meter must preserve PCM without bus copies and report ignored")) return false;
  }
  return true;
}

static bool testRetainedRecipeRebuild(
    const std::filesystem::path &directory) {
  const auto path = writePreset(
      directory, "retained.effetune_preset",
      R"json({"pipeline":[{"name":"Volume","enabled":true,"parameters":{"vl":-6},"channel":"A"}]})json");
  auto loaded = pipetune::loadDspPipeline(
      path,
      {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64});
  if (!check(loaded.pipeline != nullptr, loaded.error)) {
    return false;
  }
  std::filesystem::remove(path);
  auto rebuilt = pipetune::rebuildDspPipeline(
      *loaded.pipeline,
      {.sampleRate = 96000.0F, .maxChannels = 2, .maxFrames = 64});
  return check(rebuilt.pipeline != nullptr, rebuilt.error) &&
         check(rebuilt.pipeline->sampleRate() == 96000.0F,
               "rebuild must use the requested rate") &&
         check(rebuilt.pipeline->activePluginCount() == 1,
               "rebuild must retain the preset recipe after file removal");
}

static bool testInferredPresetChannels(const std::filesystem::path &directory) {
  const auto load = [&](std::string_view name, std::string_view json) {
    const auto path = writePreset(directory, name, json);
    return pipetune::loadDspPipeline(path,
        {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 64,
         .inferChannelsFromPreset = true});
  };
  const auto bypass = pipetune::createBypassDspPipeline(
      {.sampleRate = 48000.0F, .maxChannels = 8, .maxFrames = 64,
       .inferChannelsFromPreset = true});
  if (!check(bypass.pipeline != nullptr && bypass.pipeline->maxChannels() == 2 &&
             bypass.pipeline->outputChannelCount() == 2,
             "inferred bypass must retain the stereo input width")) return false;
  const auto explicitBypass = pipetune::createBypassDspPipeline(
      {.sampleRate = 48000.0F, .maxChannels = 8, .maxFrames = 64});
  if (!check(explicitBypass.pipeline != nullptr && explicitBypass.pipeline->maxChannels() == 8 &&
             explicitBypass.pipeline->outputChannelCount() == 8,
             "explicit-format bypass must retain its requested output width")) return false;

  const auto matrix = load("infer-matrix.effetune_preset",
      R"json({"pipeline":[{"name":"Matrix","channel":"A","parameters":{"mx":"0213"}}]})json");
  if (!check(matrix.pipeline != nullptr, matrix.error) ||
      !check(matrix.pipeline->maxChannels() == 4 && matrix.pipeline->outputChannelCount() == 4,
             "Matrix routes must extend the processing and final bus width")) return false;
  auto matrixSamples = std::vector<float>{0.4F, 0.2F, -0.3F, -0.1F,
                                          0.0F, 0.0F, 0.0F, 0.0F};
  if (!check(matrix.pipeline->process(matrixSamples, 4, 2, 0.0) == pipetune::ProcessStatus::ok,
             "inferred-width Matrix processing failed") ||
      !check(approximately(matrixSamples[4], 0.4F) && approximately(matrixSamples[5], 0.2F) &&
             approximately(matrixSamples[6], -0.3F) && approximately(matrixSamples[7], -0.1F),
             "inferred channels three and four must contain the routed stereo samples")) return false;
  const auto folded = load("infer-folded.effetune_preset",
      R"json({"pipeline":[{"name":"Channel Divider","channel":"A","parameters":{"bc":3}},
         {"name":"Matrix","channel":"A","parameters":{"mx":"0011"}}]})json");
  if (!check(folded.pipeline != nullptr, folded.error) ||
      !check(folded.pipeline->maxChannels() == 6 && folded.pipeline->outputChannelCount() == 2,
             "a final Matrix must fold a wider intermediate bus to stereo")) return false;
  const auto routed = load("infer-bus.effetune_preset",
      R"json({"pipeline":[{"name":"Channel Divider","channel":"A","outputBus":1,"parameters":{"bc":3}},
         {"name":"Matrix","channel":"A","inputBus":1,"outputBus":0,"parameters":{"mx":"2031"}}]})json");
  if (!check(routed.pipeline != nullptr, routed.error) ||
      !check(routed.pipeline->maxChannels() == 6 && routed.pipeline->outputChannelCount() == 2,
             "an intermediate bus must not extend the final main bus")) return false;
  const auto fir = load("infer-fir.effetune_preset",
      R"json({"pipeline":[{"name":"FIR Crossover","channel":"A","parameters":{"bc":3}}]})json");
  if (!check(fir.pipeline != nullptr, fir.error) ||
      !check(fir.pipeline->maxChannels() == 6 && fir.pipeline->outputChannelCount() == 6,
             "FIR Crossover bands must determine the output width")) return false;
  for (const auto effect : {"Channel Divider", "FIR Crossover"}) {
    const auto narrowedJson = std::string(R"json({"pipeline":[
        {"name":"Matrix","channel":"A","parameters":{"mx":"001102p1304p1506p17"}},
        {"name":")json") + effect + R"json(","channel":"A","parameters":{"bc":2}}]})json";
    const auto narrowed = load(std::string("infer-narrowed-") + effect + ".effetune_preset", narrowedJson);
    if (!check(narrowed.pipeline != nullptr, narrowed.error) ||
        !check(narrowed.pipeline->maxChannels() == 8 && narrowed.pipeline->outputChannelCount() == 4,
               "a final band splitter must discard lanes outside its configured stereo bands")) return false;
    const auto json = std::string(R"json({"pipeline":[{"name":")json") + effect +
        R"json(","channel":"A","parameters":{"bc":2}},
        {"name":"Volume","channel":"5","parameters":{"vl":0}}]})json";
    const auto odd = load(std::string("infer-odd-") + effect + ".effetune_preset", json);
    if (!check(odd.pipeline != nullptr, odd.error) ||
        !check(odd.pipeline->maxChannels() == 6 && odd.pipeline->outputChannelCount() == 5 &&
               odd.pipeline->activePluginCount() == 2,
               "stereo-band splitters need an even processing width with odd output addresses")) return false;
  }
  for (const auto matrixKey : {"dm", "fm", "rm"}) {
    // Route stereo input to Ch 4 without any later node declaring that channel.
    auto coefficients = std::string{};
    for (auto index = 0u; index < 50u; ++index) {
      if (index != 0) coefficients += ',';
      coefficients += index == 48u ? "-1" : "0";
    }
    const auto json = std::string(R"json({"pipeline":[{"name":"Spatial Mapper","channel":"A",
        "parameters":{"ic":2,")json") + matrixKey + "\":[" + coefficients + "]}}]}";
    const auto spatial = load(std::string("infer-spatial-") + matrixKey + ".effetune_preset", json);
    if (!check(spatial.pipeline != nullptr, spatial.error) ||
        !check(spatial.pipeline->maxChannels() == 4 && spatial.pipeline->outputChannelCount() == 4,
               "Spatial Mapper component matrices must declare their output channels")) return false;
  }
  const auto bass = load("infer-bass.effetune_preset",
      R"json({"pipeline":[{"name":"Bass Management","channel":"A",
        "parameters":{"su":8,"ro":[1,0,0,3],"rt":[8]}}]})json");
  if (!check(bass.pipeline != nullptr, bass.error) ||
      !check(bass.pipeline->maxChannels() == 4 && bass.pipeline->outputChannelCount() == 4,
             "Bass Management sub masks must extend the processing and output width")) return false;
  const auto ignored = load("infer-ignored.effetune_preset",
      R"json({"pipeline":[{"name":"Section","enabled":false},
         {"name":"Volume","channel":"16"},
         {"name":"Section","enabled":true},
         {"name":"Unknown","channel":"16"},
         {"name":"Volume","enabled":false,"channel":"16"},
         {"name":"Volume","channel":"34"}]})json");
  if (!check(ignored.pipeline != nullptr, ignored.error) ||
      !check(ignored.pipeline->maxChannels() == 4 && ignored.pipeline->outputChannelCount() == 4,
             "only enabled and supported channel selections may declare the final bus width")) return false;
  const auto invalidPairRoute = load("infer-pair-scope.effetune_preset",
      R"json({"pipeline":[{"name":"Volume","channel":"6","inputBus":1,"outputBus":1},
         {"name":"Matrix","channel":"34","parameters":{"mx":"02"}}]})json");
  if (!check(invalidPairRoute.pipeline != nullptr, invalidPairRoute.error) ||
      !check(invalidPairRoute.pipeline->maxChannels() == 6 &&
             invalidPairRoute.pipeline->outputChannelCount() == 2,
             "Matrix routes outside a selected pair must not declare extra output channels")) return false;
  for (const auto effect : {"DC Offset", "Hum Generator"}) {
    const auto json = std::string(R"json({"pipeline":[{"name":"Volume","channel":"6","inputBus":1,"outputBus":1},
        {"name":")json") + effect + R"json(","channel":"A","parameters":{"of":0.25}}]})json";
    const auto generated = load(std::string("infer-generator-") + effect + ".effetune_preset", json);
    if (!check(generated.pipeline != nullptr, generated.error) ||
        !check(generated.pipeline->maxChannels() == 6 && generated.pipeline->outputChannelCount() == 6,
               "All-channel additive sources must declare every prepared output channel")) return false;
  }
  const auto rebuilt = pipetune::rebuildDspPipeline(*folded.pipeline,
      {.sampleRate = 96000.0F, .maxChannels = 2, .maxFrames = 64,
       .inferChannelsFromPreset = true});
  return check(rebuilt.pipeline != nullptr, rebuilt.error) &&
         check(rebuilt.pipeline->maxChannels() == 6 && rebuilt.pipeline->outputChannelCount() == 2,
               "retained preset rebuild must infer the same channel layout");
}

static double triadPitch(std::span<const float> settled, double nominal) {
  // Scan one settled second with Goertzel bins spaced 0.02 Hz apart.
  // The six harmonics of the test chord all fit below 4 kHz.
  auto peak = 0.0, pitch = 0.0;
  for (auto bin = -200; bin <= 200; ++bin) {
    const auto hz = nominal + 0.02 * bin;
    const auto coefficient = 2.0 * std::cos(2.0 * std::numbers::pi * hz / 8000);
    auto previous = 0.0, older = 0.0;
    const auto stride = settled.size() / 8000;
    for (auto i = 0u; i < 8000; ++i) {
      const auto value = settled[i * stride] + coefficient * previous - older;
      older = previous;
      previous = value;
    }
    const auto power = previous * previous + older * older - coefficient * previous * older;
    if (power > peak) {
      pitch = hz;
      peak = power;
    }
  }
  return pitch;
}

static bool testJustIntonationAudio(const std::filesystem::path &directory) {
  const auto notes = std::array{261.6255653, 329.6275569, 391.9954360};
  for (const auto rate : {48000u, 96000u}) {
    const auto path = writePreset(directory, "triad.effetune_preset", rate == 48000 ?
        R"([{"nm":"Just Intonation"}])" : R"([{"nm":"Just Intonation","ch":"34","ky":"C","md":"Major"}])");
    const auto result = pipetune::loadDspPipeline(path, {static_cast<float>(rate), 2, 128, true});
    const auto latency = rate == 48000 ? 5963u : 11956u;
    const auto channels = rate == 48000 ? 2u : 4u;
    if (!check(result.pipeline != nullptr, result.error) ||
        !check(result.warnings.empty() && result.pipeline->latencyFrames() == latency &&
               result.pipeline->maxChannels() == channels, "Just Intonation must delay the selected pair"))
      return false;
    auto chord = std::vector<float>(2 * rate);
    for (auto i = rate / 10; i < rate * 8 / 5; ++i) {
      const auto time = static_cast<double>(i) / rate - 0.1;
      for (const auto note : notes)
        for (auto h = 1; h <= 6; ++h)
          chord[i] += static_cast<float>(0.11 * std::min(1.0, time * 40) *
              std::sin(2 * std::numbers::pi * note * h * time) / h);
    }
    auto pcm = std::vector<float>(channels * 128);
    auto output = std::vector<float>(chord.size());
    for (auto start = 0u; start < chord.size(); start += 128) {
      for (auto ch = 0u; ch < channels; ++ch)
        std::copy_n(chord.data() + start, 128, pcm.data() + ch * 128);
      if (!check(result.pipeline->process(pcm, channels, 128, static_cast<double>(start) / rate) ==
                 pipetune::ProcessStatus::ok, "Just Intonation must process the chord")) return false;
      for (auto i = 0u; i < 128; ++i) {
        const auto dry = start + i < latency ? 0.0F : chord[start + i - latency];
        if (channels == 4 && !check(pcm[i] == dry && pcm[128 + i] == dry,
            "unselected channels must retain the original chord with delay compensation")) return false;
        const auto sample = pcm[(channels - 1) * 128 + i];
        if (!check(std::isfinite(sample) && approximately(sample, pcm[(channels - 2) * 128 + i]),
                   "identical inputs must produce a finite, centered stereo image")) return false;
        output[start + i] = sample;
      }
    }
    const auto settled = std::span(output).subspan(latency + rate / 2, rate);
    const auto root = triadPitch(settled, notes[0]);
    const auto third = triadPitch(settled, notes[1]);
    const auto fifth = triadPitch(settled, notes[2]);
    if (!check(std::abs(root - notes[0]) < 0.1 &&
               std::abs(1200 * std::log2(third / root / 1.25)) <= 1.37 &&
               std::abs(1200 * std::log2(fifth / root / 1.5)) <= 0.20,
               "Just Intonation must bring a major chord within tolerance of 4:5:6")) return false;
  }
  return true;
}

static bool testJustIntonationSelection(const std::filesystem::path &directory) {
  for (const auto *selection : {"All", "A", "L", "Left", "R", "Right", "1", "2", "16", "34"}) {
    const auto path = writePreset(directory, "selection.effetune_preset",
        std::string(R"([{"nm":"Volume","vl":-6},{"nm":"Just Intonation","ch":")") +
        selection + R"("},{"nm":"Polarity Inversion"}])");
    const auto infer = std::string_view(selection) != "34";
    const auto loaded = pipetune::loadDspPipeline(path, {48000, 2, 128, infer});
    if (!check(loaded.pipeline != nullptr, loaded.error) ||
        !check(loaded.pipeline->activePluginCount() == 2 && loaded.pipeline->maxChannels() == 2 &&
               loaded.pipeline->outputChannelCount() == 2 && loaded.pipeline->latencyFrames() == 0 &&
               loaded.warnings.size() == 1 && loaded.warnings[0].nodeIndex == 1 &&
               loaded.warnings[0].reason.find("channel") != std::string::npos,
               "an unsupported channel selection must skip only Just Intonation without widening the bus"))
      return false;
    auto pcm = std::array{0.5F, -0.5F};
    const auto gain = std::pow(10.0F, -6.0F / 20.0F);
    if (!check(loaded.pipeline->process(pcm, 2, 1, 0) == pipetune::ProcessStatus::ok &&
               approximately(pcm[0], -0.5F * gain) && approximately(pcm[1], 0.5F * gain),
               "both neighboring effects must process the undelayed input")) return false;
  }
  const auto path = writePreset(directory, "mono.effetune_preset", R"([
    {"nm":"Just Intonation"},{"nm":"Just Intonation","ch":"1"},{"nm":"Just Intonation","en":false}
  ])");
  const auto mono = pipetune::loadDspPipeline(path, {48000, 1, 128});
  if (!check(mono.pipeline != nullptr, mono.error)) return false;
  const auto entries = mono.pipeline->presetEntries();
  return check(mono.pipeline->activePluginCount() == 1 && mono.pipeline->latencyFrames() == 5963 &&
      mono.warnings.size() == 1 && entries[0].state == pipetune::PresetEntryState::enabled &&
      entries[1].state == pipetune::PresetEntryState::ignored && entries[2].state == pipetune::PresetEntryState::off,
      "mono supports the default pair but not an explicit single channel");
}

static bool testModeSwapAndSwing(const std::filesystem::path &directory) {
  for (const auto name : {std::string_view("Mode Swap"), std::string_view("Swing")}) {
    const bool swing = name == "Swing";
    for (const auto rate : {32000, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000}) {
      const auto path = writePreset(directory, "timing.effetune_preset",
          R"([{"nm":"Volume","vl":-6},{"nm":")" + std::string(name) +
          R"(","ch":"34","am4":0,"am8":0,"am16":0}])");
      auto loaded = pipetune::loadDspPipeline(path, {static_cast<float>(rate), 2, 128, true});
      if (!check(loaded.pipeline != nullptr, loaded.error)) return false;
      const auto supported = rate != 32000 && (!swing || rate <= 192000);
      const auto latency = loaded.pipeline->latencyFrames();
      if (!check(loaded.pipeline->maxChannels() == (supported ? 4u : 2u) &&
                 loaded.pipeline->activePluginCount() == (supported ? 2u : 1u) &&
                 loaded.warnings.size() == (supported ? 0u : 1u) &&
                 (supported ? latency > 0 : latency == 0), "only available stages should affect width and latency"))
        return false;
      if (!supported) {
        auto pcm = std::array{1.0F, -1.0F};
        if (!check(loaded.pipeline->process(pcm, 2, 1, 0) == pipetune::ProcessStatus::ok &&
                   approximately(pcm[0], std::pow(10.0F, -6.0F / 20)) && approximately(pcm[1], -pcm[0]),
                   "unsupported timing effects must preserve the preceding gain")) return false;
        loaded = pipetune::rebuildDspPipeline(*loaded.pipeline, {48000, 2, 128, true});
        if (!check(loaded.pipeline && loaded.warnings.empty() && loaded.pipeline->maxChannels() == 4 &&
                   loaded.pipeline->latencyFrames() == (swing ? 13440u : 11264u),
                   "return to 48 kHz must restore the selected pair")) return false;
      }
    }
  }
  for (const auto *selection : {"All", "1", "56"}) {
    const auto preset = writePreset(directory, "mode-swap.effetune_preset",
        std::string(R"([{"nm":"Volume","vl":-6},{"nm":"Mode Swap","ch":")") + selection + R"("}])");
    const auto loaded = pipetune::loadDspPipeline(preset, {48000, 4, 128});
    auto pcm = std::array{1.0F, -1.0F, 0.F, 0.F};
    if (!check(loaded.pipeline && loaded.warnings.size() == 1 && loaded.pipeline->latencyFrames() == 0 &&
               loaded.pipeline->process(pcm, 4, 1, 0) == pipetune::ProcessStatus::ok &&
               approximately(pcm[0], std::pow(10.0F, -6.0F / 20)), "Mode Swap must bypass unavailable pairs without delay"))
      return false;
  }
  const auto mono = pipetune::loadDspPipeline(writePreset(directory, "mono-mode.effetune_preset",
      R"([{"nm":"Mode Swap"}])"), {48000, 1, 128});
  return check(mono.pipeline && mono.warnings.empty() && mono.pipeline->latencyFrames() == 11264,
               "Mode Swap must support the default channel selection on mono input");
}

static bool testJustIntonationRateChanges(const std::filesystem::path &directory) {
  const auto path = writePreset(directory, "rates.effetune_preset", R"({"pipeline":[
    {"name":"Volume","parameters":{"vl":-6}},
    {"name":"Just Intonation","channel":"34","parameters":{"ky":"F#","md":"Minor"}},
    {"name":"Polarity Inversion"}
  ]})");
  auto loaded = pipetune::loadDspPipeline(path, {48000, 2, 128, true});
  if (!check(loaded.pipeline != nullptr, loaded.error)) return false;
  std::filesystem::remove(path);
  for (const auto rate : {44100u, 96000u, 192000u, 48000u}) {
    loaded = pipetune::rebuildDspPipeline(*loaded.pipeline, {static_cast<float>(rate), 2, 128, true});
    if (!check(loaded.pipeline != nullptr, loaded.error)) return false;
    const auto latency = rate == 48000 ? 5963u : rate == 96000 ? 11956u : 0u;
    if (!check(loaded.pipeline->latencyFrames() == latency &&
               loaded.pipeline->activePluginCount() == (latency ? 3u : 2u) &&
               loaded.pipeline->maxChannels() == (latency ? 4u : 2u) &&
               loaded.pipeline->outputChannelCount() == (latency ? 4u : 2u),
               "rebuilding at the effective DSP rate must restore or skip the selected pair")) return false;
    if (latency) {
      if (!check(loaded.warnings.empty(), "a supported rate must clear bypass diagnostics")) return false;
    } else {
      auto pcm = std::array{1.0F, -1.0F};
      if (!check(loaded.warnings.size() == 1 && loaded.warnings.front().pluginName == "Just Intonation" &&
                 loaded.warnings.front().reason.find("48") != std::string::npos &&
                 loaded.pipeline->process(pcm, 2, 1, 0) == pipetune::ProcessStatus::ok &&
                 approximately(pcm[0], -std::pow(10.0F, -6.0F / 20.0F)) && approximately(pcm[1], -pcm[0]),
                 "unsupported rates must explain the bypass and preserve gain and polarity")) return false;
    }
  }
  return true;
}

static bool testUnsupportedMidiPlayer(const std::filesystem::path &directory) {
  const auto path = writePreset(directory, "midi-player.effetune_preset", R"json({"pipeline":[
    {"name":"SoundFont Player","channel":"1516","parameters":{"sf":"not-an-instrument"}},
    {"name":"SoundFont Player","enabled":false},
    {"name":"Section","enabled":false},
    {"name":"SoundFont Player"},
    {"name":"Section","enabled":true},
    {"name":"Volume","parameters":{"vl":-6}}
  ]})json");
  auto result = pipetune::loadDspPipeline(path, {48000, 2, 64, true});
  if (!check(result.pipeline != nullptr, result.error) ||
      !check(result.pipeline->activePluginCount() == 1 && result.pipeline->maxChannels() == 2 &&
          result.warnings.size() == 1 && result.warnings.front().pluginName == "SoundFont Player" &&
          result.warnings.front().reason.find("MIDI input and performance are not supported") != std::string::npos,
          "MIDI players must be diagnosed without consuming channels or suppressing supported DSP")) return false;
  const auto entries = result.pipeline->presetEntries();
  if (!check(entries[0].state == pipetune::PresetEntryState::ignored &&
      entries[1].state == pipetune::PresetEntryState::off && entries[3].state == pipetune::PresetEntryState::off,
      "disabled MIDI players must remain off without warnings")) return false;
  auto pcm = std::array<float, 4>{0.5F, -0.25F, 0.75F, -0.125F};
  const auto before = pcm;
  if (!check(result.pipeline->process(pcm, 2, 2, 0) == pipetune::ProcessStatus::ok,
      "supported DSP beside a MIDI player must process")) return false;
  for (auto index = 0u; index < pcm.size(); ++index)
    if (!check(approximately(pcm[index], before[index] * std::pow(10.0F, -6.0F / 20)),
        "supported DSP beside a MIDI player must retain its gain")) return false;
  return true;
}

static bool testLiveAudioMarkers(const std::filesystem::path &directory) {
  const auto mixedPath = writePreset(directory, "live-audio.effetune_preset", R"json({"pipeline":[
    {"name":"Volume","parameters":{"vl":-3}},
    {"name":"Live Audio Receive","channel":"1516","inputBus":3,"outputBus":0},
    {"name":"Live Audio Send","inputBus":0,"outputBus":4},
    {"name":"Live Audio Send"},
    {"name":"Live Audio Receive","enabled":false},
    {"name":"Section","enabled":false},{"name":"Live Audio Send"},
    {"name":"Section","enabled":true},{"name":"Volume","parameters":{"vl":-7}}
  ]})json");
  const auto localPath = writePreset(directory, "local-volume.effetune_preset", R"json({"pipeline":[
    {"name":"Volume","parameters":{"vl":-3}},{"name":"Volume","parameters":{"vl":-7}}
  ]})json");
  const auto onlyPath = writePreset(directory, "only-live-audio.effetune_preset", R"json({"pipeline":[
    {"name":"Live Audio Send","channel":"1516","inputBus":2,"outputBus":0}
  ]})json");
  const auto options = pipetune::PipelineBuildOptions{48000, 2, 64, true};
  const auto mixed = pipetune::loadDspPipeline(mixedPath, options);
  const auto local = pipetune::loadDspPipeline(localPath, options);
  const auto only = pipetune::loadDspPipeline(onlyPath, options);
  if (!check(mixed.pipeline != nullptr, mixed.error) || !check(local.pipeline != nullptr, local.error) ||
      !check(only.pipeline != nullptr, only.error)) return false;
  if (!check(mixed.pipeline->activePluginCount() == 2 && mixed.pipeline->maxChannels() == 2 &&
          mixed.pipeline->outputChannelCount() == 2 && mixed.pipeline->latencyFrames() == local.pipeline->latencyFrames(),
          "live audio markers must not alter local routing, width or latency") ||
      !check(mixed.warnings.size() == 3 && only.warnings.size() == 1,
          "only enabled markers in enabled sections must report a warning")) return false;
  const auto entries = mixed.pipeline->presetEntries();
  for (auto index = std::size_t{0}; index < mixed.warnings.size(); ++index) {
    const auto &warning = mixed.warnings[index];
    if (!check(warning.nodeIndex == index + 1 && warning.pluginName == entries[index + 1].name &&
            warning.reason.find("network audio") != std::string::npos &&
            entries[index + 1].state == pipetune::PresetEntryState::ignored,
            "each active marker must identify its unavailable network audio function")) return false;
  }
  if (!check(entries[4].state == pipetune::PresetEntryState::off && entries[6].state == pipetune::PresetEntryState::off,
          "disabled markers must be shown as off")) return false;
  const auto input = std::array<float, 4>{0.5F, -0.25F, 0.75F, -0.125F};
  auto markedPcm = input, localPcm = input, onlyPcm = input;
  return check(mixed.pipeline->process(markedPcm, 2, 2, 0) == pipetune::ProcessStatus::ok &&
               local.pipeline->process(localPcm, 2, 2, 0) == pipetune::ProcessStatus::ok &&
               markedPcm == localPcm && approximately(markedPcm[0], input[0] * std::pow(10.0F, -10.0F / 20)),
               "local PCM must include the gains before and after the markers") &&
         check(only.pipeline->activePluginCount() == 0 && only.pipeline->maxChannels() == 2 &&
               only.pipeline->outputChannelCount() == 2 && only.pipeline->latencyFrames() == 0 &&
               only.pipeline->process(onlyPcm, 2, 2, 0) == pipetune::ProcessStatus::ok && onlyPcm == input,
               "a marker alone must pass local stereo PCM with no delay");
}

static bool testSfzFixedPreparationBudget(const std::filesystem::path &directory) {
  auto context = pipetune::defaultPipelineLoadContext(1024);
  context.assetMemoryBytes = 1024 * 1024;
  for (const auto preset : {R"([{"nm":"Volume"}])",
                            R"([{"nm":"Volume"},{"nm":"SoundFont Note Player","en":false,"sf":"missing"}])"}) {
    const auto unused = writePreset(directory, "unused-sfz.effetune_preset", preset);
    auto result = pipetune::loadDspPipeline(unused, {48000, 2, 128}, context);
    if (!check(result.pipeline && result.pipeline->activePluginCount() == 1 && result.warnings.empty(),
               "an unused SFZ instrument must consume no preparation budget")) return false;
  }
  const auto path = writePreset(directory, "sfz-memory.effetune_preset",
      R"({"pipeline":[{"name":"SoundFont Note Player","parameters":{"dm":100,"wm":0}}]})");
  const auto tiny = pipetune::loadDspPipeline(path, {48000, 2, 128}, context);
  if (!check(!tiny.pipeline && tiny.error.find("combined asset memory budget") != std::string::npos,
      "SFZ fixed preparation must be admitted even without an assigned instrument")) return false;
  context.assetMemoryBytes = 96 * 1024 * 1024;
  auto active = pipetune::loadDspPipeline(path, {48000, 2, 128}, context);
  if (!check(active.pipeline != nullptr, active.error)) return false;
  const auto rejected = pipetune::loadDspPipeline(path, {48000, 2, 128}, context);
  if (!check(!rejected.pipeline && rejected.error.find("combined asset memory budget") != std::string::npos,
      "an active SFZ instance and its candidate must share fixed preparation admission")) return false;
  auto pcm = std::array<float, 256>{};
  if (!check(active.pipeline->process(pcm, 2, 128, 0) == pipetune::ProcessStatus::ok,
      "memory rejection must preserve the active SFZ pipeline")) return false;
  active.pipeline.reset();
  const auto recovered = pipetune::loadDspPipeline(path, {48000, 2, 128}, context);
  return check(recovered.pipeline != nullptr, "destroying an SFZ instance must release its preparation reservation");
}

int main() {
  const auto directory =
      std::filesystem::temp_directory_path() /
      ("pipetune-preset-test-" + std::to_string(static_cast<long long>(getpid())));
  std::filesystem::create_directories(directory);

  const auto effects212 = testEffeTune212Processors(directory);
  const auto analog = testAnalogMeter(directory);
  const auto attack = testEffeTune211Processor(directory, "Attack Tonal Balance");
  const auto bass = testEffeTune211Processor(directory, "Bass Extender");
  const auto bassWidth = testBassExtenderProcessingWidth(directory);
  const auto visualizers = testVisualizationPresets(directory);
  const auto midi = testUnsupportedMidiPlayer(directory);
  const auto memory = testSfzFixedPreparationBudget(directory);
  const auto selection = testJustIntonationSelection(directory);
  const auto rates = testJustIntonationRateChanges(directory);
  const auto passed = selection && rates && testModeSwapAndSwing(directory) && testJustIntonationAudio(directory) &&
      memory && midi && testLiveAudioMarkers(directory) && effects212 && analog && testPresetEntries(directory) && attack && bass && bassWidth && visualizers &&
      testFirCrossoverRouting(directory) && testFirCrossoverBands(directory) &&
      testEffeTune210Pipeline(directory) && testSpatialMapper(directory) && testTvAudioSimulator(directory) &&
      testBypassPipeline() && testCanonicalPreset(directory) && testDefaultChannelSelection(directory) &&
      testLegacyPreset(directory) && testEffeTune26Pipeline(directory) &&
      testGeneratedAssetDsp(directory) &&
      testTubeSimulator25Models(directory) &&
      testCassetteFlutterRange(directory) &&
      testTubeSimulatorLatency(directory) &&
      testChannelLatencyCompensation(directory) &&
      testBalanceChannelPairs(directory) &&
      testRawLegacyPipeline(directory) && testRejectedInputs(directory) &&
      testRuntimeBounds(directory) && testEffeTune27Multichannel(directory) &&
      testRetainedRecipeRebuild(directory) && testInferredPresetChannels(directory);
  std::filesystem::remove_all(directory);
  return passed ? 0 : 1;
}
