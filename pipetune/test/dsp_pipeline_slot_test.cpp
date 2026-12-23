/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include "dsp_pipeline_edit.h"
#include "preparation_dispatcher.h"
#include "remote_editor.h"
#include "dsp_idle_runtime_state.h"

#include "pipetune/dsp_backend.h"
#include "pipetune/dsp_pipeline.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(__SSE__) || defined(_M_X64)
#include <immintrin.h>
#endif

static bool check(bool condition, std::string_view message) {
  if (!condition) {
    std::cerr << message << '\n';
  }
  return condition;
}

static std::filesystem::path writeVolumePreset(
    const std::filesystem::path &directory, std::string_view name,
    int decibels) {
  const auto path = directory / name;
  auto stream = std::ofstream(path, std::ios::binary);
  stream << R"json({"pipeline":[{"name":"Volume","enabled":true,"parameters":{"vl":)json"
         << decibels << R"json(},"channel":"A"}]})json";
  return path;
}

static std::filesystem::path writeDcOffsetPreset(
    const std::filesystem::path &directory) {
  const auto path = directory / "dc-offset.effetune_preset";
  auto stream = std::ofstream(path, std::ios::binary);
  stream << R"json({"pipeline":[{"name":"DC Offset","enabled":true,"parameters":{"of":0.5},"channel":"A"}]})json";
  return path;
}

static std::filesystem::path writeDelayPreset(
    const std::filesystem::path &directory) {
  const auto path = directory / "delay.effetune_preset";
  auto stream = std::ofstream(path, std::ios::binary);
  stream << R"json({"pipeline":[{"name":"Delay","enabled":true,"parameters":{"pd":0,"ds":1,"dp":0,"hd":20000,"ld":20,"mx":100,"fb":0,"pp":0},"channel":"A"}]})json";
  return path;
}

static std::filesystem::path writeTubeSimulatorPreset(
    const std::filesystem::path &directory) {
  const auto path = directory / "tube-simulator.effetune_preset";
  auto stream = std::ofstream(path, std::ios::binary);
  stream << R"json({"pipeline":[{"name":"Tube Simulator","enabled":true,"parameters":{}}]})json";
  return path;
}

static std::filesystem::path writeMatrixPreset(
    const std::filesystem::path &directory, std::string_view name,
    std::string_view routes) {
  const auto path = directory / name;
  auto stream = std::ofstream(path, std::ios::binary);
  stream << R"json({"pipeline":[{"name":"Matrix","enabled":true,"channel":"All","parameters":{"mx":")json"
         << routes << R"json("}}]})json";
  return path;
}

static std::unique_ptr<pipetune::DspPipeline> loadPipeline(
    const std::filesystem::path &path) {
  auto loaded = pipetune::loadDspPipeline(
      path, {.sampleRate = 48000.0F, .maxChannels = 2, .maxFrames = 32});
  if (loaded.pipeline == nullptr) {
    std::cerr << loaded.error << '\n';
  }
  return std::move(loaded.pipeline);
}

static bool approximately(float actual, float expected) {
  return std::abs(actual - expected) <= 1.0e-6F;
}

static bool allApproximately(std::span<const float> samples, float expected);

static bool testMatrixResetRoutes(const std::filesystem::path &directory) {
  struct Scenario {
    std::string_view name;
    std::string_view routes;
    std::vector<float> expected;
  };
  auto wide = std::vector<float>(16, 0.0F);
  wide[0] = 16.0F / 64.0F;
  wide[15] = 1.0F / 64.0F;
  const auto scenarios = std::vector<Scenario>{
      {"swap.effetune_preset", "0110", {2.0F / 64.0F, 1.0F / 64.0F}},
      {"empty.effetune_preset", "", {0.0F, 0.0F}},
      {"sum.effetune_preset", "001000", {4.0F / 64.0F, 0.0F}},
      {"phase.effetune_preset", "p0011", {-1.0F / 64.0F, 2.0F / 64.0F}},
      {"sixteen.effetune_preset", "0ff0", wide},
  };
  for (const auto &scenario : scenarios) {
    const auto path = writeMatrixPreset(directory, scenario.name, scenario.routes);
    const auto channels = static_cast<std::uint32_t>(scenario.expected.size());
    auto loaded = pipetune::loadDspPipeline(path,
        {.sampleRate = 48000.0F, .maxChannels = channels, .maxFrames = 128});
    if (!check(loaded.pipeline != nullptr, loaded.error) ||
        !check(loaded.warnings.empty() && loaded.pipeline->activePluginCount() == 1,
            "Matrix route scenario must prepare one active plugin")) return false;
    const auto render = [&](std::uint32_t frames, double time) {
      auto samples = std::vector<float>(std::size_t{channels} * frames);
      for (auto channel = std::size_t{0}; channel < channels; ++channel)
        std::fill_n(samples.begin() + channel * frames, frames,
            (channel + 1.0F) / 64.0F);
      if (!check(loaded.pipeline->process(samples, channels, frames, time) ==
              pipetune::ProcessStatus::ok, "Matrix processing failed")) return false;
      for (auto channel = std::size_t{0}; channel < channels; ++channel)
        for (auto frame = 0u; frame < frames; ++frame)
          if (!check(approximately(samples[channel * frames + frame],
                  scenario.expected[channel]), "Matrix routing PCM differs")) return false;
      return true;
    };
    if (!check(loaded.pipeline->reset() == pipetune::ProcessStatus::ok,
            "Matrix reset before processing failed")) return false;
    for (const auto frames : {32u, 64u, 128u})
      if (!render(frames, 0.0) ||
          !check(loaded.pipeline->reset() == pipetune::ProcessStatus::ok,
              "Matrix reset after processing failed") ||
          !render(frames, frames / 48000.0)) return false;
  }
  return true;
}

static bool testMatrixIdleResume(const std::filesystem::path &directory) {
  const auto path = writeMatrixPreset(directory, "matrix-idle.effetune_preset", "0110");
  auto pipeline = loadPipeline(path);
  if (pipeline == nullptr) return false;
  auto slot = pipetune::DspPipelineSlot(std::move(pipeline));
  constexpr auto frames = 32u;
  constexpr auto policy = pipetune::DspIdlePolicy{.timeoutMilliseconds = 100};
  auto at = std::uint32_t{0};
  const auto process = [&](bool active) {
    auto samples = std::vector<float>(2 * frames, 0.0F);
    if (active) {
      std::fill_n(samples.begin(), frames, 0.25F);
      std::fill_n(samples.begin() + frames, frames, 0.5F);
    }
    const auto result = slot.processWithIdle(samples, 2, frames,
        at / 48000.0, policy);
    at += frames;
    if (!check(result.status == pipetune::ProcessStatus::ok,
            "Matrix slot processing failed")) return pipetune::DspActivity::bypassed;
    if (active && !check(allApproximately(std::span(samples).first(frames), 0.5F) &&
            allApproximately(std::span(samples).subspan(frames), 0.25F),
            "Matrix route changed after idle reset")) return pipetune::DspActivity::bypassed;
    return result.activity;
  };
  if (!check(process(true) == pipetune::DspActivity::active,
          "Matrix must start active")) return false;
  if (!check(slot.resetProcessingState() == pipetune::ProcessStatus::ok &&
             process(true) == pipetune::DspActivity::active,
             "a stream boundary must preserve Matrix routing")) return false;
  auto sleeping = false;
  for (auto block = 0u; block < 300u; ++block)
    if (process(false) == pipetune::DspActivity::sleeping) {
      sleeping = true;
      break;
    }
  if (!check(sleeping, "Matrix did not suspend after the frame-based idle timeout"))
    return false;
  const auto stopped = slot.performanceCounters().processedFrames;
  if (!check(process(false) == pipetune::DspActivity::sleeping &&
          slot.performanceCounters().processedFrames == stopped,
          "sleeping Matrix must skip native processing")) return false;
  return check(process(true) == pipetune::DspActivity::active &&
          slot.performanceCounters().processedFrames > stopped,
          "Matrix route must resume after idle reset");
}

static bool testReplacementChangesPcm(
    const std::filesystem::path &positivePath,
    const std::filesystem::path &negativePath) {
  auto initial = loadPipeline(positivePath);
  auto replacement = loadPipeline(negativePath);
  if (initial == nullptr || replacement == nullptr) {
    return false;
  }
  auto slot = pipetune::DspPipelineSlot(std::move(initial));
  auto samples = std::vector<float>{0.25F};
  const auto initialResult =
      slot.processWithGeneration(samples, 1, 1, 0.0);
  if (!check(initialResult.status == pipetune::ProcessStatus::ok,
             "initial slot processing failed") ||
      !check(initialResult.generation == 0,
             "initial pipeline generation must be zero") ||
      !check(approximately(samples[0],
                           0.25F * std::pow(10.0F, 6.0F / 20.0F)),
             "initial slot PCM differs") ||
      !check(slot.performanceCounters().processedFrames == 1,
             "initial DSP frame count differs") ||
      !check(slot.performanceCounters().processingNanoseconds > 0,
             "initial DSP processing time was not measured")) {
    return false;
  }

  const auto initialCounters = slot.performanceCounters();
  slot.replace(std::move(replacement));
  samples[0] = 0.25F;
  const auto replacementResult =
      slot.processWithGeneration(samples, 1, 1, 0.1);
  return check(replacementResult.status == pipetune::ProcessStatus::ok,
               "replacement slot processing failed") &&
         check(replacementResult.generation == 1,
               "replacement pipeline generation must advance") &&
         check(approximately(samples[0],
                             0.25F * std::pow(10.0F, -6.0F / 20.0F)),
               "replacement slot PCM differs") &&
         check(slot.activePluginCount() == 1,
               "slot must report replacement plugin count") &&
         check(slot.performanceCounters().processedFrames == 2,
               "DSP frame count must survive pipeline replacement") &&
         check(slot.performanceCounters().processingNanoseconds >=
                   initialCounters.processingNanoseconds,
               "DSP processing time must survive pipeline replacement");
}

static bool testBypassDoesNotReportDspWork() {
  auto created = pipetune::createBypassDspPipeline(
      {.sampleRate = 48000.0F, .maxChannels = 1, .maxFrames = 32});
  if (!check(created.pipeline != nullptr, created.error)) {
    return false;
  }
  auto slot = pipetune::DspPipelineSlot(std::move(created.pipeline));
  auto samples = std::vector<float>(32, 0.25F);
  const auto result = slot.processWithIdle(
      samples, 1, 32, 0.0, {.timeoutMilliseconds = 100});
  if (!check(result.status == pipetune::ProcessStatus::ok,
             "bypass slot processing failed") ||
      !check(result.activity == pipetune::DspActivity::bypassed,
             "bypass slot must report bypassed activity")) {
    return false;
  }
  const auto counters = slot.performanceCounters();
  return check(counters.processedFrames == 0 &&
                   counters.processingNanoseconds == 0,
               "bypass must not be counted as EffeTune DSP work");
}

static bool testActivePipelineLatencyTracksReplacement(
    const std::filesystem::path &latencyPresetPath,
    const std::filesystem::path &zeroLatencyPresetPath) {
  auto initial = loadPipeline(latencyPresetPath);
  auto replacement = loadPipeline(zeroLatencyPresetPath);
  if (initial == nullptr || replacement == nullptr) {
    return false;
  }
  auto slot = pipetune::DspPipelineSlot(std::move(initial));
  if (!check(slot.activeLatencyFrames() == 64,
             "slot must expose the active aggregate DSP latency")) {
    return false;
  }
  slot.replace(std::move(replacement));
  return check(slot.activeLatencyFrames() == 0,
               "slot latency must follow pipeline replacement");
}

static bool allApproximately(std::span<const float> samples,
                             float expected) {
  for (const auto sample : samples) {
    if (!approximately(sample, expected)) {
      return false;
    }
  }
  return true;
}

static bool testIdleSuspensionFadesGeneratedOutputAndStopsDsp(
    const std::filesystem::path &presetPath) {
  auto pipeline = loadPipeline(presetPath);
  if (pipeline == nullptr) {
    return false;
  }
  auto slot = pipetune::DspPipelineSlot(std::move(pipeline));
  constexpr auto policy =
      pipetune::DspIdlePolicy{.timeoutMilliseconds = 100};
  auto samples = std::vector<float>(32, 0.0F);
  auto result = pipetune::DspIdleProcessResult{};

  for (auto block = std::uint32_t{0}; block < 150; ++block) {
    std::fill(samples.begin(), samples.end(), 0.0F);
    result = slot.processWithIdle(
        samples, 1, 32, static_cast<double>(block * 32) / 48000.0,
        policy);
    if (!check(result.status == pipetune::ProcessStatus::ok,
               "DSP failed during the silence allowance") ||
        !check(result.activity == pipetune::DspActivity::draining,
               "silent DSP must drain before the timeout")) {
      return false;
    }
  }
  if (!check(allApproximately(samples, 0.5F),
             "source-generating DSP must remain audible through the timeout") ||
      !check(slot.performanceCounters().processedFrames == 4800,
             "DSP work before the timeout differs")) {
    return false;
  }

  std::fill(samples.begin(), samples.end(), 0.0F);
  result = slot.processWithIdle(samples, 1, 32, 0.1, policy);
  if (!check(result.status == pipetune::ProcessStatus::ok &&
                 result.activity == pipetune::DspActivity::draining,
             "DSP must drain while applying the suspension fade") ||
      !check(approximately(samples.front(), 0.5F) &&
                 samples.back() > 0.0F &&
                 samples.back() < samples.front(),
             "DSP suspension fade did not attenuate generated output")) {
    return false;
  }

  for (auto block = std::uint32_t{0}; block < 7; ++block) {
    std::fill(samples.begin(), samples.end(), 0.0F);
    result = slot.processWithIdle(
        samples, 1, 32,
        0.1 + static_cast<double>((block + 1) * 32) / 48000.0,
        policy);
  }
  if (!check(result.status == pipetune::ProcessStatus::ok &&
                 result.activity == pipetune::DspActivity::sleeping,
             "DSP did not suspend after the fade") ||
      !check(approximately(samples.back(), 0.0F),
             "suspension fade must end at exact silence")) {
    return false;
  }

  const auto sleepingCounters = slot.performanceCounters();
  std::fill(samples.begin(), samples.end(), -0.0F);
  result = slot.processWithIdle(samples, 1, 32, 0.2, policy);
  if (!check(result.status == pipetune::ProcessStatus::ok &&
                 result.activity == pipetune::DspActivity::sleeping,
             "signed zero must keep DSP suspended") ||
      !check(slot.performanceCounters().processedFrames ==
                 sleepingCounters.processedFrames,
             "suspended silence must not invoke native DSP") ||
      !check(allApproximately(samples, 0.0F),
             "suspended DSP must produce exact silence")) {
    return false;
  }

  samples.resize(64);
  std::fill(samples.begin(), samples.end(), 0.0F);
  samples[32] = std::numeric_limits<float>::denorm_min();
  result = slot.processWithIdle(samples, 2, 32, 0.3, policy);
  return check(result.status == pipetune::ProcessStatus::ok &&
                   result.activity == pipetune::DspActivity::active,
               "non-zero subnormal input must wake DSP") &&
         check(slot.performanceCounters().processedFrames ==
                   sleepingCounters.processedFrames + 32,
               "the first non-zero block must be processed after wake") &&
         check(allApproximately(samples, 0.5F),
               "the waking block must not be discarded");
}

static bool testStaleDspActivityCannotOverwriteControlState() {
  auto state = pipetune::DspIdleRuntimeState(
      {.timeoutMilliseconds = 100}, pipetune::DspActivity::active);
  const auto processingSnapshot = state.load();
  const auto policyChanged = state.replacePolicy(
      {}, pipetune::DspActivity::active);
  if (!check(policyChanged,
             "DSP idle runtime policy change was not reported") ||
      !check(!state.tryReplaceActivity(
                  processingSnapshot, pipetune::DspActivity::sleeping),
             "stale DSP callback overwrote a newer policy")) {
    return false;
  }
  const auto ignored = state.load();
  if (!check(!pipetune::dspIdlePolicyIsEnabled(ignored.policy) &&
                 ignored.activity == pipetune::DspActivity::active,
             "policy replacement did not remain internally consistent")) {
    return false;
  }

  const auto beforeBypass = state.load();
  state.replaceActivity(pipetune::DspActivity::bypassed);
  return check(!state.tryReplaceActivity(
                   beforeBypass, pipetune::DspActivity::draining),
               "stale DSP callback overwrote explicit bypass") &&
         check(state.load().activity == pipetune::DspActivity::bypassed,
               "explicit bypass activity was not retained");
}

static bool testIgnoredIdlePolicyKeepsDspActive(
    const std::filesystem::path &presetPath) {
  auto pipeline = loadPipeline(presetPath);
  if (pipeline == nullptr) {
    return false;
  }
  auto slot = pipetune::DspPipelineSlot(std::move(pipeline));
  auto samples = std::vector<float>(32, 0.0F);
  const auto result = slot.processWithIdle(samples, 1, 32, 0.0, {});
  return check(result.status == pipetune::ProcessStatus::ok &&
                   result.activity == pipetune::DspActivity::active,
               "ignored idle policy must keep DSP active") &&
         check(slot.performanceCounters().processedFrames == 32,
               "ignored idle policy must invoke native DSP") &&
         check(allApproximately(samples, 0.5F),
               "ignored idle policy must preserve generated output");
}

static bool testRouteEdits(const std::filesystem::path &directory) {
  const auto path = directory / "route.effetune_preset";
  const auto chain = [](bool swapped, bool send, int volume) {
    const auto gain = std::string(R"({"nm":"Volume","ch":"L","vl":)") + std::to_string(volume) +
        (send ? R"(,"ib":1})" : "}");
    const auto clip = std::string(R"({"nm":"Hard Clipping","ch":"L","th":-12)") +
        (send ? R"(,"ob":1})" : "}");
    return "[" + (swapped ? clip + "," + gain : gain + "," + clip) +
        R"(,{"nm":"Delay","ch":"R","pd":0,"ds":1,"dp":0,"hd":20000,"ld":20,"mx":100,"fb":0,"pp":0}])";
  };
  const auto load = [&](const std::string &recipe) {
    std::ofstream(path) << recipe;
    return pipetune::loadDspPipeline(path, {48000, 2, 32}).pipeline;
  };
  auto first = load(chain(false, false, -6));
  auto expectedChain = load(chain(true, false, -6));
  if (!check(first && expectedChain && first->activePluginCount() == 3, "load editable routing")) return false;
  auto slot = pipetune::DspPipelineSlot(std::move(first));
  auto reference = pipetune::DspPipelineSlot(std::move(expectedChain));
  const auto generation = slot.activeGeneration();
  auto changed = false;
  auto peaks = 0u;
  for (auto block = 0u; block < 14; ++block) {
    if (block == 1 || block == 6) {
      auto next = std::make_shared<const std::string>(chain(true, block == 6, -6));
      auto edit = pipetune::DspPipelineEdit(slot);
      if (!check(pipetune::runPreparation<bool>([&] { return edit.prepare(next, {}, {}); }) &&
                 edit.commit(slot, {}, {}) && slot.activeGeneration() == generation,
                 "publish order and bus changes while preserving the active engine")) return false;
      if (block == 6) {
        reference.replace(load(*next));
        auto prior = std::array<float, 64>{};
        for (auto i = 0u; i < block; ++i) {
          std::fill_n(prior.begin(), 32, i == 0 ? 0.9f * std::pow(10.0f, -6.0f / 20) : 0.9f);
          if (!check(reference.process(prior, 2, 32, i / 1500.0) == pipetune::ProcessStatus::ok,
                     "prime the reference clipping filter")) return false;
        }
      }
    }
    if (block == 10) {
      const auto next = std::make_shared<const std::string>(chain(true, true, -12));
      if (!check(slot.updateParameters(next) && reference.updateParameters(next),
                 "update the correct Volume instance after reordering")) return false;
    }
    auto actual = std::array<float, 64>{};
    std::fill_n(actual.begin(), 32, 0.9f);
    if (block == 0) actual[32] = 1;
    auto expected = actual;
    // Both clipping filters must see the same input before the reorder.
    if (block == 0) std::fill_n(expected.begin(), 32, 0.9f * std::pow(10.0f, -6.0f / 20));
    if (!check(slot.process(actual, 2, 32, block / 1500.0) == pipetune::ProcessStatus::ok &&
               reference.process(expected, 2, 32, block / 1500.0) == pipetune::ProcessStatus::ok,
               "render reordered and reference pipelines")) return false;
    if (block == 0) changed = std::abs(actual[31] - expected[31]) > 0.05f;
    for (auto i = 0u; i < 32; ++i) {
      if (block && !check(std::abs(actual[i] - expected[i]) < 1e-6, "clipping and volume must use the new order and buses"))
        return false;
      if (block < 6 && !check(actual[i+32] == expected[i+32], "retain the delay line across reordering")) return false;
      if (std::abs(actual[i+32]) > 0.5f) {
        if (!check(block * 32 + i == 48, "the delay impulse must stay at sample 48")) return false;
        ++peaks;
      }
    }
  }
  return check(changed && peaks == 1, "reordering must change clipping and deliver the pending impulse once");
}

static bool testMixedRemoteEdits(const std::filesystem::path &directory) {
  const auto path = directory / "mixed.effetune_preset";
  std::ofstream(path) << R"({"pipeline":[
    {"name":"Volume","parameters":{"vl":0}},
    {"name":"VST 3","channel":"1516","parameters":{"kd":"fx","st":"body-vst"}},
    {"nm":"Audio Unit","kd":"inst","st":"body-au"},
    {"nm":"Volume","vl":0},{"nm":"Polarity Inversion"},{"nm":"MD Simulator","ob":1}
  ]})";
  auto loaded = pipetune::loadDspPipeline(path, {48000, 2, 32, true});
  if (!check(loaded.pipeline && loaded.pipeline->maxChannels() == 2 &&
             loaded.pipeline->activePluginCount() == 4 && loaded.warnings.size() == 2 &&
             loaded.warnings[0].nodeIndex == 1 && loaded.warnings[1].nodeIndex == 2,
             "external plug-ins must warn without reserving channels")) return false;
  auto slot = pipetune::DspPipelineSlot(std::move(loaded.pipeline));
  auto editor = pipetune::RemoteEditor{
    [&] { return pipetune::RemotePipelineSnapshot{slot.recipe(), false}; },
    [&](std::shared_ptr<const std::string> recipe, std::optional<bool>, cardio::cancellation)
        -> cardio::promise<std::string> {
      if (slot.updateParameters(recipe)) co_return std::string{};
      auto edit = pipetune::DspPipelineEdit(slot);
      if (co_await edit.prepare(recipe, {}, {}) && edit.commit(slot, {}, {})) co_return std::string{};
      co_return "edit rejected";
    }};
  if (!check(editor.refresh().find("body-") == std::string::npos, "state must omit native plug-in data")) return false;
  for (const auto index : {0, 1}) {
    const auto reply = pipetune::runPreparation<pipetune::RemoteReply>([&] {
      return editor.request(std::string(R"({"seq":1,"op":"params","index":)") +
          std::to_string(index) + R"(,"params":{"vl":-6}})", {});
    });
    if (!check(reply.ack.find(R"("ok":true)") != std::string::npos &&
               slot.recipe()->find("body-vst") != std::string::npos && slot.recipe()->find("body-au") != std::string::npos,
               "visible stage indices must preserve both local plug-in states")) return false;
    auto pcm = std::array<float, 64>{};
    for (auto block = 0; block < 100; ++block) {
      pcm.fill(0.5F);
      if (slot.process(pcm, 2, 32, block / 1500.0) != pipetune::ProcessStatus::ok) return false;
    }
    if (!check(approximately(pcm.back(), -0.5F * std::pow(10.0F, -6.0F * (index + 1) / 20)),
               "both sides of an omitted plug-in must apply their own gain and retain polarity")) return false;
  }
  const auto mode = pipetune::runPreparation<pipetune::RemoteReply>([&] {
    return editor.request(R"json({"seq":2,"op":"params","index":3,"params":{"md":"LP2 (132 kbps)"}})json", {});
  });
  return check(mode.ack.find(R"("ok":true)") != std::string::npos,
               "an external plug-in must not force an engine replacement on a mode edit");
}

static bool testChannelDividerEdits(const std::filesystem::path &directory) {
  const auto path = directory / "divider.effetune_preset";
  const auto options = pipetune::PipelineBuildOptions{96000, 8, 128, true};
  const auto backend = pipetune::loadDspBackend(pipetune::DspBackendKind::scalar);
  if (!check(backend.backend != nullptr, backend.error)) return false;
  // Match EffeTune's queued frequency change, then repeat with audio pending upstream.
  for (const std::string_view source : {"delay", "reverb", "quiet"}) {
    const auto prefix = source == "delay" ?
        R"({"nm":"Delay","ds":20,"mx":100,"fb":0,"dp":0,"hd":20000,"ld":20},)" :
        source == "reverb" ? R"({"nm":"FDN Reverb","rt":2,"dm":0,"wm":100,"md":0},)" : "";
    std::ofstream(path) << '[' << prefix <<
        R"({"nm":"Channel Divider","ch":"A","bc":4,"f1":1000,"s1":-24,"f2":4000,"f3":12000}])";
    auto loaded = pipetune::loadDspPipeline(path, options, backend.backend);
    if (!check(loaded.pipeline && loaded.pipeline->outputChannelCount() == 8, "load four stereo bands")) return false;
    auto slot = pipetune::DspPipelineSlot(std::move(loaded.pipeline));
    const auto generation = slot.activeGeneration();
    auto editor = pipetune::RemoteEditor{
        [&] { return pipetune::RemotePipelineSnapshot{slot.recipe(), false}; },
        [&](std::shared_ptr<const std::string> recipe, std::optional<bool>, cardio::cancellation cancel)
            -> cardio::promise<std::string> {
          if (!slot.updateParameters(recipe)) {
            auto fresh = std::move(co_await pipetune::DspPipeline::buildFromRecipe(
                recipe, options, backend.backend, {}, cancel));
            if (!fresh.pipeline) co_return fresh.error;
            slot.replace(std::move(fresh.pipeline));
          }
          co_return std::string{};
        }};
    const auto change = [&](std::string_view parameters) {
      const auto message = std::string(R"({"seq":1,"op":"params","index":)") + (source == "quiet" ? "0" : "1") +
          R"(,"params":{)" + std::string(parameters) + "}}";
      const auto reply = pipetune::runPreparation<pipetune::RemoteReply>([&] { return editor.request(message, {}); });
      return reply.ack.find(R"("ok":true)") != std::string::npos;
    };
    auto peak = 0.0F;
    auto peakFrame = 0u;
    for (auto start = 0u; start < 16384; start += 128) {
      if (start == 8192 && !check(change(R"("f1":50)"), "first divider change")) return false;
      if (start == 8320 && !check(change(R"("f1":200)"), "queued divider change")) return false;
      auto pcm = std::array<float, 8 * 128>{};
      if (source == "quiet" && start < 8192) {
        for (auto i = 0u; i < 128; ++i)
          pcm[i] = pcm[128 + i] = static_cast<float>(1e-6 * std::sin(2 * std::numbers::pi * (start + i + 25) / 96));
      } else if ((source == "delay" && start == 8064) || (source == "reverb" && start == 0)) {
        pcm[0] = pcm[128] = 1;
      }
      if (slot.process(pcm, 8, 128, start / 96000.0) != pipetune::ProcessStatus::ok) return false;
      if (start < 8192) continue;
      for (auto i = 0u; i < pcm.size(); ++i) {
        if (!std::isfinite(pcm[i])) return false;
        if (std::abs(pcm[i]) > peak) {
          peak = std::abs(pcm[i]);
          peakFrame = start + i % 128;
        }
      }
    }
    if (source == "delay") {
      if (!check(peak > 0.1F && peakFrame >= 9984 && peakFrame < 10112,
                 "the pending 20 ms delay must arrive after both frequency changes")) return false;
    } else if (source == "reverb") {
      if (!check(peak > 1e-5F, "the pre-edit reverb tail must keep sounding")) return false;
    } else {
      if (!check(peak < 1e-5F, "a quiet signal must stay quiet during queued divider changes")) return false;
      const auto accepted = slot.recipe();
      if (!check(!change(R"("f1":1)") && slot.recipe() == accepted, "reject an invalid frequency")) return false;
      // A 500 Hz tone must move from the second band to the first on file reload.
      for (auto pass = 0u; pass < 2; ++pass) {
        if (pass) {
          std::ofstream(path) << R"([{"nm":"Channel Divider","ch":"A","bc":4,"f1":1500,"s1":-24,"f2":6000,"f3":15000}])";
          auto edit = pipetune::DspPipelineEdit(slot);
          if (!check(pipetune::runPreparation<bool>([&] { return edit.prepare({}, path, {}); }) &&
                     edit.commit(slot, {}, {}), "reload several frequencies without replacing the pipeline")) return false;
        }
        auto energy = std::array<double, 2>{};
        for (auto start = 0u; start < 8192; start += 128) {
          auto pcm = std::array<float, 8 * 128>{};
          for (auto i = 0u; i < 128; ++i)
            pcm[i] = static_cast<float>(0.1 * std::sin(2 * std::numbers::pi * (start + i) / 192));
          if (slot.process(pcm, 8, 128, (16384 + pass * 8192 + start) / 96000.0) != pipetune::ProcessStatus::ok)
            return false;
          if (start < 4096) continue;
          for (auto band = 0u; band < 2; ++band) {
            for (auto i = 0u; i < 128; ++i) energy[band] += std::pow(pcm[band * 256 + i], 2);
          }
        }
        if (!check(energy[1 - pass] > 100 * energy[pass], "500 Hz must follow the edited cutoff")) return false;
      }
      if (!check(change(R"("f2":5000,"f3":13000)") && slot.activeGeneration() == generation,
                 "editing several cutoffs must keep the current pipeline") ||
          !check(change(R"("s2":-48,"f2":4500)") && slot.activeGeneration() != generation,
                 "changing a slope must use the normal replacement path") ||
          !check(change(R"("bc":3,"f1":800)") && slot.outputChannelCount() == 6,
                 "a combined frequency and band-count edit must resize the output")) return false;
    }
  }
  return true;
}

static bool testLiveLatencyChanges(const std::filesystem::path &directory) {
  const auto path = directory / "retime.effetune_preset";
  const auto recipe = [](std::string_view mode) {
    const auto effect = mode.ends_with("on") || mode.ends_with("off") ?
        std::string(R"({"nm":")") + std::string(mode.substr(0, mode.rfind('/'))) +
            R"(","en":)" + (mode.ends_with("on") ? "true}" : "false}") :
        std::string(R"({"nm":"MD Simulator","mx":0,"md":")") + std::string(mode) +
            R"("},{"nm":"Just Intonation","ch":"All"})";
    return "[" + effect + R"(,{"nm":"Delay","ch":"34","ds":20,"mx":100,"fb":0,"dp":0,"hd":20000,"ld":20}])";
  };
  const auto load = [&](const std::string &json) {
    std::ofstream(path) << json;
    return pipetune::loadDspPipeline(path, {48000, 4, 128}).pipeline;
  };
  using Mode = std::pair<std::string_view, unsigned>;
  for (const auto &modes : {std::vector<Mode>{{"SP (292 kbps)", 3026}, {"LP2 (132 kbps)", 3154},
                                {"LP4 (66 kbps)", 3154}, {"SP (292 kbps)", 3026}},
                            std::vector<Mode>{{"Just Intonation/off", 0}, {"Just Intonation/on", 5963},
                                              {"Just Intonation/off", 0}, {"Just Intonation/on", 5963}},
                            std::vector<Mode>{{"Mode Swap/off", 0}, {"Mode Swap/on", 11264}, {"Mode Swap/off", 0}},
                            std::vector<Mode>{{"Swing/off", 0}, {"Swing/on", 13440}, {"Swing/off", 0}}}) {
    auto initial = load(recipe(modes.front().first));
    if (!check(initial && initial->latencyFrames() == modes.front().second &&
                   initial->activePluginCount() == (modes.front().first.ends_with("/off") ? 1u : 2u),
               "initial DSP latency and enabled count")) return false;
    auto slot = pipetune::DspPipelineSlot(std::move(initial));
    auto at = 0u;
    for (auto step = 1u; step < modes.size(); ++step) {
      const auto [mode, latency] = modes[step];
      const auto next = std::make_shared<const std::string>(recipe(mode));
      auto fresh = load(*next);
      if (!check(fresh && fresh->latencyFrames() == latency, "latency of a freshly loaded mode")) return false;
      for (auto start = 0u; start < 16384; start += 128) {
        if (start == 128) {
          auto edit = pipetune::DspPipelineEdit(slot);
          if (!pipetune::runPreparation<bool>([&] { return edit.prepare(next, {}, {}); }) ||
              !edit.commit(slot, {}, {})) slot.replace(load(*next));
          if (!check(slot.activeLatencyFrames() == latency && slot.activePluginCount() == fresh->activePluginCount(),
                     "a live mode change must publish its latency and enabled count")) return false;
        }
        // The third channel has an impulse in flight at the edit. Its 20 ms
        // delay places it beyond the transition fade even with no compensation.
        // The first and fourth get simultaneous impulses after the transition.
        auto pcm = std::array<float, 512>{};
        if (start == 0) pcm[256] = 1;
        if (start == 1024) pcm[0] = pcm[384] = 0.5F;
        auto reference = pcm;
        if (!check(slot.process(pcm, 4, 128, at / 48000.0) == pipetune::ProcessStatus::ok &&
                   fresh->process(reference, 4, 128, start / 48000.0) == pipetune::ProcessStatus::ok,
                   "render live and freshly loaded latency paths")) return false;
        for (auto i = 0u; i < 128; ++i) {
          if (!approximately(pcm[256 + i], start + i == 960 + latency ? 1.0F : 0.0F)) {
            std::cerr << mode << " frame " << start + i << " pending impulse " << pcm[256 + i]
                      << " fresh " << reference[256 + i] << " due " << 960 + latency << '\n';
            return false;
          }
          if (!check(approximately(pcm[i], reference[i]) && approximately(pcm[384 + i], reference[384 + i]) &&
                     approximately(pcm[i], start + i == 1024 + latency ? 0.5F : 0.0F),
                     "live processing and compensated channels must align with a fresh pipeline")) return false;
        }
        at += 128;
      }
    }
  }
  return true;
}

static bool testEditPreservesReverbTail(const std::filesystem::path &directory) {
  const auto path = directory / "remote-tail.effetune_preset";
  const auto recipe = [](int gain) {
    return std::string(R"([{"nm":"FDN Reverb","rt":2,"dm":0,"wm":100,"md":0},{"nm":"Volume","vl":)") +
        std::to_string(gain) + "}]";
  };
  std::ofstream(path) << recipe(0);
  const auto reference = loadPipeline(path);
  auto slot = pipetune::DspPipelineSlot(loadPipeline(path));
  if (!reference) return false;
  auto tailEnergy = 0.0, errorEnergy = 0.0;
  for (unsigned block = 0; block < 500; ++block) {
    // An editor can send several full chain snapshots between two audio callbacks.
    if (block == 100) for (const auto gain : {-2, -4, -6}) {
      const auto value = std::make_shared<const std::string>(recipe(gain));
      if (!slot.updateParameters(value)) {
        std::ofstream(path) << *value;
        slot.replace(loadPipeline(path));
      }
    }
    auto dry = std::array<float, 64>{};
    if (block == 0) dry[0] = dry[32] = 1;
    auto edited = dry;
    const auto time = block * 32.0 / 48000;
    if (reference->process(dry, 2, 32, time) != pipetune::ProcessStatus::ok ||
        slot.process(edited, 2, 32, time) != pipetune::ProcessStatus::ok) return false;
    if (block < 120) continue; // Volume's native gain ramp has settled.
    for (std::size_t i = 0; i < dry.size(); ++i) {
      const auto expected = dry[i] * std::pow(10.0, -6.0 / 20);
      tailEnergy += expected * expected;
      const auto difference = edited[i] - expected;
      errorEnergy += difference * difference;
    }
  }
  return check(tailEnergy > 1e-6 && errorEnergy < tailEnergy * 1e-8,
      "the pre-edit FDN reverb tail must keep sounding at the last edited gain");
}

static bool testEngineResetClearsDelayState(
    const std::filesystem::path &presetPath) {
  auto reference = loadPipeline(presetPath);
  auto resetPipeline = loadPipeline(presetPath);
  if (reference == nullptr || resetPipeline == nullptr) {
    return false;
  }
  auto referenceSamples = std::vector<float>(32, 0.0F);
  auto resetSamples = std::vector<float>(32, 0.0F);
  referenceSamples[0] = 1.0F;
  resetSamples[0] = 1.0F;
  if (!check(reference->process(referenceSamples, 1, 32, 0.0) ==
                 pipetune::ProcessStatus::ok &&
                 resetPipeline->process(resetSamples, 1, 32, 0.0) ==
                     pipetune::ProcessStatus::ok,
             "delay setup processing failed") ||
      !check(resetPipeline->reset() == pipetune::ProcessStatus::ok,
             "native engine reset failed")) {
    return false;
  }
  std::fill(referenceSamples.begin(), referenceSamples.end(), 0.0F);
  std::fill(resetSamples.begin(), resetSamples.end(), 0.0F);
  if (!check(reference->process(referenceSamples, 1, 32, 32.0 / 48000.0) ==
                 pipetune::ProcessStatus::ok &&
                 resetPipeline->process(resetSamples, 1, 32,
                                        32.0 / 48000.0) ==
                     pipetune::ProcessStatus::ok,
             "delay verification processing failed")) {
    return false;
  }
  const auto referencePeak = *std::max_element(referenceSamples.begin(),
                                                referenceSamples.end());
  return check(referencePeak > 0.9F,
               "delay reference did not retain its impulse") &&
         check(allApproximately(resetSamples, 0.0F),
               "engine reset must clear retained delay audio");
}

static bool testNativeProcessingEnablesDenormalFlush(
    const std::filesystem::path &presetPath) {
#if defined(__SSE__) || defined(_M_X64)
  auto pipeline = loadPipeline(presetPath);
  if (pipeline == nullptr) {
    return false;
  }
  auto slot = pipetune::DspPipelineSlot(std::move(pipeline));
  auto samples = std::vector<float>{0.25F};
  constexpr auto denormalModeMask = static_cast<unsigned int>(
      _MM_FLUSH_ZERO_MASK | _MM_DENORMALS_ZERO_MASK);
  const auto originalControl = _mm_getcsr();
  const auto disabledControl = originalControl & ~denormalModeMask;
  _mm_setcsr(disabledControl);
  const auto status = slot.process(samples, 1, 1, 0.0);
  const auto configuredControl = _mm_getcsr();
  _mm_setcsr(originalControl);
  constexpr auto exceptionStatusMask =
      static_cast<unsigned int>(_MM_EXCEPT_MASK);

  return check(status == pipetune::ProcessStatus::ok,
               "native processing failed while configuring denormal mode") &&
         check((configuredControl & denormalModeMask) == denormalModeMask,
               "native processing must enable FTZ and DAZ") &&
         check((configuredControl &
                ~(denormalModeMask | exceptionStatusMask)) ==
                   (disabledControl &
                    ~(denormalModeMask | exceptionStatusMask)),
               "native processing must preserve unrelated MXCSR state");
#else
  static_cast<void>(presetPath);
  return true;
#endif
}

static bool testConcurrentReplacementProducesOnlyCompletePipelines(
    const std::filesystem::path &positivePath,
    const std::filesystem::path &negativePath) {
  auto initial = loadPipeline(positivePath);
  auto replacement = loadPipeline(negativePath);
  if (initial == nullptr || replacement == nullptr) {
    return false;
  }
  auto slot = pipetune::DspPipelineSlot(std::move(initial));
  auto started = std::atomic<bool>{false};
  auto replaced = std::atomic<bool>{false};
  auto observedReplacement = std::atomic<bool>{false};
  auto failed = std::atomic<bool>{false};
  const auto positive = 0.25F * std::pow(10.0F, 6.0F / 20.0F);
  const auto negative = 0.25F * std::pow(10.0F, -6.0F / 20.0F);

  auto processor = std::thread([&] {
    started.store(true, std::memory_order_release);
    for (auto iteration = std::uint32_t{0}; iteration < 1000000;
         ++iteration) {
      auto samples = std::vector<float>{0.25F};
      const auto result = slot.processWithGeneration(
          samples, 1, 1,
          static_cast<double>(iteration) / 48000.0);
      const auto generationMatches =
          (result.generation == 0 &&
           approximately(samples[0], positive)) ||
          (result.generation == 1 &&
           approximately(samples[0], negative));
      if (result.status != pipetune::ProcessStatus::ok ||
          !generationMatches) {
        failed.store(true, std::memory_order_relaxed);
        break;
      }
      if (replaced.load(std::memory_order_acquire) &&
          approximately(samples[0], negative)) {
        observedReplacement.store(true, std::memory_order_release);
        break;
      }
    }
  });

  while (!started.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }
  slot.replace(std::move(replacement));
  replaced.store(true, std::memory_order_release);
  processor.join();
  return check(!failed.load(std::memory_order_relaxed),
               "concurrent replacement produced invalid PCM") &&
         check(observedReplacement.load(std::memory_order_acquire),
               "processor did not observe the replacement pipeline");
}

static bool testStagedReplacementCanCommitAndRollback(
    const std::filesystem::path &positivePath,
    const std::filesystem::path &negativePath) {
  auto initial = loadPipeline(positivePath);
  auto replacement = loadPipeline(negativePath);
  if (initial == nullptr || replacement == nullptr) {
    return false;
  }
  auto slot = pipetune::DspPipelineSlot(std::move(initial));
  const auto originalRecipe = slot.recipe();
  slot.stageReplacement(std::move(replacement));
  if (!check(slot.recipe() == originalRecipe, "editors must see the last committed recipe until the output is ready")) {
    return false;
  }
  auto samples = std::vector<float>{0.25F};
  if (!check(slot.hasStagedReplacement(),
             "staged replacement must retain rollback state") ||
      !check(slot.process(samples, 1, 1, 0.0) ==
                 pipetune::ProcessStatus::ok &&
                 approximately(samples[0],
                               0.25F * std::pow(10.0F, -6.0F / 20.0F)),
             "staged replacement must become active")) {
    return false;
  }

  auto renegotiated = slot.rebuildActive(
      {.sampleRate = 96000.0F, .maxChannels = 2, .maxFrames = 32});
  if (!check(renegotiated.pipeline != nullptr, renegotiated.error)) return false;
  slot.replace(std::move(renegotiated.pipeline));
  samples = {0.25F, 0.5F};
  if (!check(slot.hasStagedReplacement() &&
             slot.process(samples, 2, 1, 0.0) == pipetune::ProcessStatus::ok &&
             approximately(samples[1], 0.5F * std::pow(10.0F, -6.0F / 20.0F)),
             "format renegotiation must retain the original rollback pipeline")) return false;
  slot.rollbackStaged();
  samples.resize(1);
  samples[0] = 0.25F;
  if (!check(!slot.hasStagedReplacement(),
             "rollback must close the transaction") ||
      !check(slot.process(samples, 1, 1, 0.1) ==
                 pipetune::ProcessStatus::ok &&
                 approximately(samples[0],
                               0.25F * std::pow(10.0F, 6.0F / 20.0F)),
             "rollback must restore the exact previous pipeline")) {
    return false;
  }

  auto rebuilt = slot.rebuildActive(
      {.sampleRate = 96000.0F, .maxChannels = 1, .maxFrames = 32});
  if (!check(rebuilt.pipeline != nullptr, rebuilt.error) ||
      !check(rebuilt.pipeline->sampleRate() == 96000.0F,
             "slot rebuild must use its retained recipe")) {
    return false;
  }
  slot.stageReplacement(std::move(rebuilt.pipeline));
  slot.commitStaged();
  return check(!slot.hasStagedReplacement(),
               "commit must release rollback state");
}

static bool testBackendReplacementPreservesCounters(
    const std::filesystem::path &presetPath) {
  const auto backends = pipetune::discoverDspBackends();
  if (!check(backends.scalar.backend != nullptr, backends.scalar.error) ||
      !check(backends.simd.backend != nullptr, backends.simd.error)) {
    return false;
  }
  auto initial = pipetune::loadDspPipeline(
      presetPath,
      {.sampleRate = 48000.0F, .maxChannels = 1, .maxFrames = 32},
      backends.scalar.backend);
  if (!check(initial.pipeline != nullptr, initial.error)) {
    return false;
  }
  auto slot = pipetune::DspPipelineSlot(std::move(initial.pipeline));
  auto samples = std::vector<float>{0.25F};
  if (!check(slot.process(samples, 1, 1, 0.0) ==
                 pipetune::ProcessStatus::ok,
             "scalar pipeline processing failed before backend switch")) {
    return false;
  }
  const auto before = slot.performanceCounters();
  auto replacement = slot.rebuildActive(
      {.sampleRate = 48000.0F, .maxChannels = 1, .maxFrames = 32},
      backends.simd.backend);
  if (!check(replacement.pipeline != nullptr, replacement.error) ||
      !check(replacement.pipeline->backendKind() ==
                 pipetune::DspBackendKind::simd,
             "backend rebuild must use SIMD")) {
    return false;
  }
  slot.replace(std::move(replacement.pipeline));
  samples[0] = 0.25F;
  return check(slot.backendKind() == pipetune::DspBackendKind::simd,
               "slot must expose its effective replacement backend") &&
         check(slot.process(samples, 1, 1, 0.1) ==
                   pipetune::ProcessStatus::ok,
               "SIMD pipeline processing failed after backend switch") &&
         check(slot.performanceCounters().processedFrames ==
                   before.processedFrames + 1,
               "backend switch must preserve cumulative DSP frames") &&
         check(slot.performanceCounters().processingNanoseconds >=
                   before.processingNanoseconds,
               "backend switch must preserve cumulative DSP time");
}

static bool testStoppedSpatialMapperResumesWithoutPreviousAudio(
    const std::filesystem::path &directory) {
  const auto path = directory / "source-resume-spatial.effetune_preset";
  {
    auto file = std::ofstream(path, std::ios::binary);
    file << R"json({"pipeline":[{"name":"Spatial Mapper","channel":"All","parameters":{"ic":2}}]})json";
  }
  const auto options = pipetune::PipelineBuildOptions{
      .sampleRate = 96000.0F, .maxChannels = 2, .maxFrames = 256};
  auto loaded = pipetune::loadDspPipeline(path, options);
  auto fresh = pipetune::loadDspPipeline(path, options);
  if (!check(loaded.pipeline != nullptr && fresh.pipeline != nullptr,
             loaded.error + fresh.error)) return false;
  auto slot = pipetune::DspPipelineSlot(std::move(loaded.pipeline));
  constexpr auto frames = 256u;
  constexpr auto policy = pipetune::DspIdlePolicy{.timeoutMilliseconds = 3000};
  for (auto start = 0u; start < 8192u; start += frames) {
    auto previousAudio = std::vector<float>(2u * frames, 0.25F);
    if (!check(slot.processWithIdle(previousAudio, 2, frames,
                start / 96000.0, policy).status == pipetune::ProcessStatus::ok,
               "Spatial Mapper failed while playing the previous source")) return false;
  }

  // A paused capture stream delivers no silent blocks, so the idle policy
  // cannot drain the previous source or reset the native delay history.
  auto stale = std::vector<float>(2u * frames, 0.10F);
  if (!check(slot.processWithIdle(stale, 2, frames, 10.0, policy).status ==
                 pipetune::ProcessStatus::ok,
             "Spatial Mapper failed when the new source resumed") ||
      !check(std::any_of(stale.begin(), stale.end(),
                         [](float value) { return value > 0.05F; }),
             "the paused source must leave an audible DSP history")) return false;

  const auto counters = slot.performanceCounters();
  const auto generation = slot.activeGeneration();
  if (!check(slot.resetProcessingState() == pipetune::ProcessStatus::ok,
             "resuming a source must reset DSP delay history") ||
      !check(slot.activeGeneration() == generation &&
             slot.performanceCounters().processedFrames == counters.processedFrames &&
             slot.activePluginCount() == 1,
             "resetting DSP history must retain the preset and cumulative counters")) return false;

  auto audibleNewAudio = 0.0;
  for (auto start = 0u; start < slot.activeLatencyFrames() + 1024u;
       start += frames) {
    auto audio = std::vector<float>(2u * frames, 0.10F);
    auto expected = audio;
    const auto processed = slot.processWithIdle(audio, 2, frames,
        start / 96000.0, policy);
    if (!check(processed.status == pipetune::ProcessStatus::ok &&
               processed.activity == pipetune::DspActivity::active &&
               fresh.pipeline->process(expected, 2, frames,
                   start / 96000.0) == pipetune::ProcessStatus::ok,
               "Spatial Mapper failed after the source boundary")) return false;
    for (auto index = std::size_t{0}; index < audio.size(); ++index) {
      if (!check(std::abs(audio[index] - expected[index]) <= 3.0e-5F,
                 "the resumed source must match a fresh Spatial Mapper"))
        return false;
      audibleNewAudio += static_cast<double>(audio[index]) * audio[index];
    }
  }
  return check(audibleNewAudio > 0.01,
               "the new source must remain audible after resetting DSP history");
}

static bool testAttackBassIdlePolicy(const std::filesystem::path &directory) {
  const auto backends = pipetune::discoverDspBackends();
  for (const auto name : {"Attack Tonal Balance", "Bass Extender"}) {
    for (const auto &backend : {backends.scalar.backend, backends.simd.backend}) {
      const auto path = directory / "attack-bass-idle.effetune_preset";
      {
        auto file = std::ofstream(path);
        file << "{\"pipeline\":[{\"name\":\"" << name << "\",\"channel\":\"All\"}]}";
      }
      auto loaded = pipetune::loadDspPipeline(path,
          {.sampleRate = 48000, .maxChannels = 2, .maxFrames = 128}, backend);
      if (!check(loaded.pipeline != nullptr, loaded.error)) return false;
      const auto latency = loaded.pipeline->latencyFrames();
      auto slot = pipetune::DspPipelineSlot(std::move(loaded.pipeline));
      for (auto start = 0u; start < latency + 8192u; start += 128u) {
        auto audio = std::vector<float>(256u, 0.1F);
        if (!check(slot.processWithIdle(audio, 2, 128, start / 48000.0,
                       {.timeoutMilliseconds = 100}).status == pipetune::ProcessStatus::ok,
                   "new DSP must run before the idle transition")) return false;
      }
      for (auto start = 0u; start < 9600u; start += 128u) {
        auto audio = std::vector<float>(256u, 0.0F);
        const auto result = slot.processWithIdle(audio, 2, 128, 2.0 + start / 48000.0,
                                                 {.timeoutMilliseconds = 100});
        if (!check(result.status == pipetune::ProcessStatus::ok,
                   "new DSP must process the idle transition")) return false;
        if (start >= 5040u &&
            !check(result.activity == pipetune::DspActivity::sleeping && allApproximately(audio, 0.0F),
                   "new DSP must reach silent sleep after timeout plus fade frames")) return false;
      }
      const auto before = slot.performanceCounters();
      auto silence = std::vector<float>(256u, 0.0F);
      if (!check(slot.processWithIdle(silence, 2, 128, 3.0, {.timeoutMilliseconds = 100}).activity ==
                     pipetune::DspActivity::sleeping &&
                     slot.performanceCounters().processedFrames == before.processedFrames,
                 "sleep must skip native DSP processing")) return false;
      auto fresh = pipetune::loadDspPipeline(path,
          {.sampleRate = 48000, .maxChannels = 2, .maxFrames = 128}, backend);
      if (!check(fresh.pipeline != nullptr, fresh.error)) return false;
      auto energy = 0.0;
      for (auto start = 0u; start < latency + 8192u; start += 128u) {
        auto audio = std::vector<float>(256u);
        for (auto i = 0u; i < audio.size(); ++i)
          audio[i] = 0.1F * std::sin(static_cast<float>(start + i % 128u) * 0.013F);
        auto expected = audio;
        const auto result = slot.processWithIdle(audio, 2, 128, 4.0 + start / 48000.0,
                                                 {.timeoutMilliseconds = 100});
        if (!check(result.status == pipetune::ProcessStatus::ok &&
                       result.activity == pipetune::DspActivity::active &&
                       fresh.pipeline->process(expected, 2, 128, 4.0 + start / 48000.0) == pipetune::ProcessStatus::ok &&
                       audio == expected,
                   "waking DSP must clear its history and match fresh PCM beyond its latency")) return false;
        for (const double value : audio) energy += value * value;
      }
      if (!check(std::isfinite(energy) && energy > 0.01,
                 "waking DSP must produce audible output after its analysis delay")) return false;
    }
  }
  return true;
}

static bool testBassManagementIdlePolicy(const std::filesystem::path &directory) {
  const auto backends = pipetune::discoverDspBackends();
  for (const auto phase : {"IIR", "Linear"}) {
    for (const auto &backend : {backends.scalar.backend, backends.simd.backend}) {
      const auto path = directory / "bass-management-idle.effetune_preset";
      {
        auto file = std::ofstream(path);
        file << R"({"pipeline":[{"name":"Bass Management","channel":"All","parameters":{"ph":")"
             << phase << R"(","tp":"8192","su":2,"ro":[1,3],"rt":[2]}}]})";
      }
      auto loaded = pipetune::loadDspPipeline(path, {48000.0F, 2u, 128u}, backend);
      auto reference = pipetune::loadDspPipeline(path, {48000.0F, 2u, 128u}, backend);
      if (!check(loaded.pipeline != nullptr && reference.pipeline != nullptr,
                 loaded.error + reference.error)) return false;
      const auto latency = loaded.pipeline->latencyFrames();
      auto slot = pipetune::DspPipelineSlot(std::move(loaded.pipeline));
      // Prepare both convolvers before sleep. Waking preserves the prepared IR
      // while resetting delay and filter history, unlike an unprepared new FIR.
      for (auto start = 0u; start < 262144u; start += 128u) {
        auto audio = std::vector<float>(256u, 0.1F);
        auto expected = audio;
        if (slot.processWithIdle(audio, 2, 128, start / 48000.0, {}).status != pipetune::ProcessStatus::ok ||
            reference.pipeline->process(expected, 2, 128, start / 48000.0) != pipetune::ProcessStatus::ok) return false;
      }
      for (auto start = 0u; start < 9600u; start += 128u) {
        auto audio = std::vector<float>(256u, 0.0F);
        const auto result = slot.processWithIdle(audio, 2, 128, 6.0 + start / 48000.0, {.timeoutMilliseconds = 100});
        if (!check(result.status == pipetune::ProcessStatus::ok,
                   "Bass Management sleep transition failed")) return false;
        if (start >= 5040u && !check(result.activity == pipetune::DspActivity::sleeping && allApproximately(audio, 0.0F),
                                   "Bass Management must fade to silent sleep")) return false;
      }
      const auto before = slot.performanceCounters();
      auto silence = std::vector<float>(256u, 0.0F);
      if (!check(slot.processWithIdle(silence, 2, 128, 7.0, {.timeoutMilliseconds = 100}).activity ==
                     pipetune::DspActivity::sleeping && slot.performanceCounters().processedFrames == before.processedFrames,
                 "sleep must stop Bass Management DSP calls") ||
          !check(slot.resetProcessingState() == pipetune::ProcessStatus::ok,
                 "a stream boundary must retain the prepared Bass Management asset") ||
          !check(reference.pipeline->reset() == pipetune::ProcessStatus::ok, "reference FIR reset failed")) return false;
      auto subEnergy = 0.0;
      for (auto start = 0u; start < latency + 8192u; start += 128u) {
        auto audio = std::vector<float>(256u, 0.0F);
        for (auto i = 0u; i < 128u; ++i) audio[i] = 0.1F * std::sin((start + i) * 0.002F);
        auto expected = audio;
        const auto result = slot.processWithIdle(audio, 2, 128, 8.0 + start / 48000.0, {.timeoutMilliseconds = 100});
        if (!check(result.status == pipetune::ProcessStatus::ok && result.activity == pipetune::DspActivity::active &&
                       reference.pipeline->process(expected, 2, 128, start / 48000.0) == pipetune::ProcessStatus::ok && audio == expected,
                   "Bass Management wake must match a reset prepared FIR without stale history")) return false;
        for (auto i = 128u; i < 256u; ++i) subEnergy += double{audio[i]} * audio[i];
      }
      if (!check(subEnergy > 0.01, "Bass Management sub output must resume after wake")) return false;
    }
  }
  return true;
}

static bool testTvIdlePolicy(const std::filesystem::path &directory) {
  const auto path = directory / "tv-idle.effetune_preset";
  {
    auto file = std::ofstream(path);
    file << R"json({"pipeline":[{"name":"TV Audio Simulator","parameters":{"rd":false},"channel":"All"}]})json";
  }
  const auto backends = pipetune::discoverDspBackends();
  for (const auto rate : {48000.0F, 96000.0F}) {
    const auto backend = rate == 48000.0F || backends.simd.backend == nullptr ?
        backends.scalar.backend : backends.simd.backend;
    auto loaded = pipetune::loadDspPipeline(path,
        {.sampleRate = rate, .maxChannels = 2, .maxFrames = 128}, backend);
    auto reference = pipetune::loadDspPipeline(path,
        {.sampleRate = rate, .maxChannels = 2, .maxFrames = 128}, backend);
    if (!check(loaded.pipeline != nullptr, loaded.error) ||
        !check(reference.pipeline != nullptr, reference.error)) return false;
    auto slot = pipetune::DspPipelineSlot(std::move(loaded.pipeline));
    auto ignored = pipetune::DspPipelineSlot(std::move(reference.pipeline));
    const auto timeout = static_cast<std::uint32_t>(rate / 10.0F);
    const auto fade = static_cast<std::uint32_t>(rate / 200.0F);
    auto energy = 0.0;
    for (auto start = 0u; start < timeout * 2u; start += 128u) {
      auto audio = std::vector<float>(256, 0.0F);
      auto expected = audio;
      const auto actual = slot.processWithIdle(audio, 2, 128, start / static_cast<double>(rate),
                                               {.timeoutMilliseconds = 100});
      const auto continued = ignored.processWithIdle(expected, 2, 128, start / static_cast<double>(rate), {});
      if (!check(actual.status == pipetune::ProcessStatus::ok && continued.status == pipetune::ProcessStatus::ok &&
                     continued.activity == pipetune::DspActivity::active,
                 "TV idle processing must succeed and ignore must stay active")) return false;
      for (auto ch = 0u; ch < 2; ++ch) {
        for (auto i = 0u; i < 128; ++i) {
          const auto position = start + i;
          const auto gain = position < timeout ? 1.0F : position >= timeout + fade ? 0.0F :
              static_cast<float>(timeout + fade - position - 1u) / static_cast<float>(fade - 1u);
          if (!check(approximately(audio[ch * 128u + i], expected[ch * 128u + i] * gain),
                     "TV receiver noise must follow the exact idle fade")) return false;
          const double sample = expected[ch * 128u + i];
          energy += sample * sample;
        }
      }
      if (start >= timeout + fade &&
          !check(actual.activity == pipetune::DspActivity::sleeping,
                 "TV receiver must sleep after its input silence timeout")) return false;
    }
    const auto counters = slot.performanceCounters();
    if (!check(std::isfinite(energy) && energy > 1.0e-6,
               "broadcast off must generate receiver noise on silent input") ||
        !check(counters.processedFrames < ignored.performanceCounters().processedFrames,
               "sleep must stop TV DSP calls")) return false;
    auto audio = std::vector<float>(256, 0.0F);
    audio[0] = 0.25F;
    const auto awake = slot.processWithIdle(audio, 2, 128, 1.0, {.timeoutMilliseconds = 100});
    auto fresh = pipetune::loadDspPipeline(path,
        {.sampleRate = rate, .maxChannels = 2, .maxFrames = 128}, backend);
    if (!check(fresh.pipeline != nullptr, fresh.error)) return false;
    auto expected = std::vector<float>(256, 0.0F);
    expected[0] = 0.25F;
    if (!check(fresh.pipeline->process(expected, 2, 128, 1.0) == pipetune::ProcessStatus::ok &&
                   awake.status == pipetune::ProcessStatus::ok && awake.activity == pipetune::DspActivity::active &&
                   slot.performanceCounters().processedFrames == counters.processedFrames + 128,
                 "TV must resume processing on the first nonzero input block")) return false;
    for (auto i = 0u; i < audio.size(); ++i)
      if (!check(approximately(audio[i], expected[i]),
                 "TV wake must have reset its receiver and random histories")) return false;
  }
  return true;
}

static bool testMeasurementIdlePolicy(const std::filesystem::path &directory) {
  constexpr auto rate = 48000u;
  constexpr auto block = 128u;
  auto programme = std::vector<float>(rate);
  auto random = std::uint32_t{0x12481248};
  auto previous = 0.0;
  for (auto i = 0u; i < rate; ++i) {
    random = random * 1664525u + 1013904223u;
    const auto noise = static_cast<double>(random >> 8u) / 8388608.0 - 1.0;
    const auto t = i / static_cast<double>(rate);
    const auto snareTime = t - 0.5;
    programme[i] = static_cast<float>(
        0.2 * std::sin(2 * std::numbers::pi * (50 * t + 2.7 * (1 - std::exp(-t / 0.03)))) * std::exp(-t / 0.12) +
        (snareTime < 0 ? 0 : (0.13 * noise + 0.08 * std::sin(2 * std::numbers::pi * 190 * snareTime)) * std::exp(-snareTime / 0.06)) +
        0.04 * (noise - previous) * std::exp(-std::fmod(t, 0.25) / 0.02));
    previous = noise;
  }
  const auto backends = pipetune::discoverDspBackends();
  for (const auto name : {"Tonal Balance EQ", "Rhythm Analyzer"}) {
    const auto path = directory / "measurement-idle.effetune_preset";
    {
      auto file = std::ofstream(path);
      file << "{\"pipeline\":[{\"name\":\"" << name << "\",\"channel\":\"All\",\"parameters\":"
           << R"({"at":100,"tg":"Tilt","ts":-12,"rg":12,"mn":100,"mx":140,"ck":true}}]})";
    }
    for (const auto &backend : {backends.scalar.backend, backends.simd.backend}) {
      for (const auto timeout : {0u, 100u}) {
        auto loaded = pipetune::loadDspPipeline(path, {rate, 2, block}, backend);
        auto reference = pipetune::loadDspPipeline(path, {rate, 2, block}, backend);
        if (!check(loaded.pipeline != nullptr && reference.pipeline != nullptr,
                   loaded.error + reference.error)) return false;
        auto slot = pipetune::DspPipelineSlot(std::move(loaded.pipeline));
        auto changed = 0.0;
        auto resumedChange = 0.0;
        auto position = 0u;
        for (auto phase = 0u; phase < 3u; ++phase) {
          if (phase == 2u && timeout != 0u &&
              !check(reference.pipeline->reset() == pipetune::ProcessStatus::ok,
                     "sleep reference must reset")) return false;
          const auto total = phase == 0u ? rate * 20u : phase == 1u ? 9600u : rate * 10u;
          for (auto start = 0u; start < total; start += block, position += block) {
            auto audio = std::vector<float>(2u * block, 0.0F);
            if (phase != 1u)
              for (auto i = 0u; i < block; ++i)
                audio[i] = audio[block + i] = programme[(start + i) % rate];
            const auto input = audio;
            auto expected = audio;
            const auto before = slot.performanceCounters();
            const auto actual = slot.processWithIdle(audio, 2, block, position / static_cast<double>(rate),
                                                     {.timeoutMilliseconds = timeout});
            if (!check(actual.status == pipetune::ProcessStatus::ok &&
                           reference.pipeline->process(expected, 2, block, position / static_cast<double>(rate)) ==
                               pipetune::ProcessStatus::ok, "measurement idle processing failed")) return false;
            if (phase == 1u && start >= 5120u) {
              if (!check(timeout == 0u ?
                             actual.activity == pipetune::DspActivity::active &&
                                 slot.performanceCounters().processedFrames == before.processedFrames + block :
                             actual.activity == pipetune::DspActivity::sleeping &&
                                 slot.performanceCounters().processedFrames == before.processedFrames &&
                                 allApproximately(audio, 0.0F),
                         "idle policy must select continuous measurement or reset and suspension")) return false;
            }
            if (phase != 1u || timeout == 0u)
              for (auto i = 0u; i < audio.size(); ++i)
                if (!check(std::abs(audio[i] - expected[i]) < 1e-6F,
                           "wake must match reset PCM; Ignore must match uninterrupted PCM")) return false;
            if (phase == 0u)
              for (auto i = 0u; i < audio.size(); ++i) changed += std::abs(audio[i] - input[i]);
            if (phase == 2u)
              for (auto i = 0u; i < audio.size(); ++i) resumedChange += std::abs(audio[i] - input[i]);
          }
        }
        if (!check(changed > 1.0 && resumedChange > 1.0,
                   "measurement must establish audible correction/clicks before sleep and after wake")) return false;
        std::cout << name << " idle=" << timeout << " before=" << changed << " resumed=" << resumedChange << '\n';
      }
    }
  }
  return true;
}

int main() {
  const auto directory =
      std::filesystem::temp_directory_path() /
      ("pipetune-slot-test-" + std::to_string(static_cast<long long>(getpid())));
  std::filesystem::create_directories(directory);
  const auto positive =
      writeVolumePreset(directory, "positive.effetune_preset", 6);
  const auto negative =
      writeVolumePreset(directory, "negative.effetune_preset", -6);
  const auto dcOffset = writeDcOffsetPreset(directory);
  const auto delay = writeDelayPreset(directory);
  const auto tubeSimulator = writeTubeSimulatorPreset(directory);
  const auto passed = testMixedRemoteEdits(directory) && testChannelDividerEdits(directory) &&
                      testLiveLatencyChanges(directory) && testRouteEdits(directory) &&
                      testEditPreservesReverbTail(directory) && testMatrixResetRoutes(directory) && testMatrixIdleResume(directory) &&
                      testMeasurementIdlePolicy(directory) && testBassManagementIdlePolicy(directory) && testAttackBassIdlePolicy(directory) && testTvIdlePolicy(directory) && testReplacementChangesPcm(positive, negative) &&
                      testBypassDoesNotReportDspWork() &&
                      testActivePipelineLatencyTracksReplacement(
                          tubeSimulator, positive) &&
                      testIdleSuspensionFadesGeneratedOutputAndStopsDsp(
                          dcOffset) &&
                      testStaleDspActivityCannotOverwriteControlState() &&
                      testIgnoredIdlePolicyKeepsDspActive(dcOffset) &&
                      testEngineResetClearsDelayState(delay) &&
                      testNativeProcessingEnablesDenormalFlush(positive) &&
                      testConcurrentReplacementProducesOnlyCompletePipelines(
                          positive, negative) &&
                      testStagedReplacementCanCommitAndRollback(
                          positive, negative) &&
                      testBackendReplacementPreservesCounters(positive) &&
                      testStoppedSpatialMapperResumesWithoutPreviousAudio(directory);
  std::filesystem::remove_all(directory);
  return passed ? 0 : 1;
}
