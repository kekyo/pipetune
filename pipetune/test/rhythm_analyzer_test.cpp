/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include "pipetune/dsp_pipeline.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <string>
#include <unistd.h>
#include <vector>

static bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << message << '\n';
  return condition;
}

// A deterministic 120 BPM kick/snare pattern with eighth-note hats. This uses
// only synthesized PCM, and exercises the product path with telemetry disabled.
static std::vector<float> groove(std::uint32_t rate) {
  auto audio = std::vector<float>(rate);
  auto state = std::uint32_t{0x12481248};
  auto previous = 0.0;
  for (auto i = 0u; i < rate; ++i) {
    state = state * 1664525u + 1013904223u;
    const auto noise = static_cast<double>(state >> 8u) / 8388608.0 - 1.0;
    const auto t = i / static_cast<double>(rate);
    const auto kick = 0.2 * std::sin(2 * std::numbers::pi *
        (50 * t + 2.7 * (1 - std::exp(-t / 0.03)))) * std::exp(-t / 0.12);
    const auto snareTime = t - 0.5;
    const auto snare = snareTime < 0 ? 0.0 :
        (0.13 * noise + 0.08 * std::sin(2 * std::numbers::pi * 190 * snareTime)) *
        std::exp(-snareTime / 0.06);
    const auto hat = 0.04 * (noise - previous) * std::exp(-std::fmod(t, 0.25) / 0.02);
    audio[i] = static_cast<float>(kick + snare + hat);
    previous = noise;
  }
  return audio;
}

static bool testClicks(const std::filesystem::path &path) {
  struct Case {
    std::uint32_t rate;
    std::uint32_t channels;
    std::string_view selection;
    std::uint32_t first;
    std::uint32_t width;
    std::string_view mode;
  };
  const auto cases = std::array{
      Case{48000, 4, "All", 0, 2, "band"}, Case{48000, 4, "All", 0, 2, "drums"},
      Case{32000, 1, "All", 0, 1, "drums"}, Case{44100, 2, "All", 0, 2, "band"},
      Case{88200, 4, "34", 2, 2, "drums"}, Case{96000, 16, "15", 14, 1, "band"},
      Case{176400, 16, "1516", 14, 2, "drums"}, Case{192000, 1, "1", 0, 1, "band"},
      Case{384000, 2, "All", 0, 2, "drums"}, Case{64000, 6, "All", 0, 2, "drums"}};
  const auto backends = pipetune::discoverDspBackends();
  for (const auto &backend : {backends.scalar.backend, backends.simd.backend}) {
    auto bandClicks = std::vector<float>{};
    for (const auto &c : cases) {
      const auto table = groove(c.rate);
      auto reference = std::vector<float>{};
      for (const auto click : {true, false}) {
        {
          auto file = std::ofstream(path);
          file << "{\"pipeline\":[{\"name\":\"Rhythm Analyzer\",\"channel\":\"" << c.selection
               << "\",\"parameters\":{\"mn\":100,\"mx\":140,\"ck\":" << (click ? "true" : "false")
               << ",\"dm\":\"" << c.mode
               << "\",\"sp\":16,\"vt\":false,\"vm\":false,\"ve\":false,\"vl\":false}}]}";
        }
        auto loaded = pipetune::loadDspPipeline(path,
            {static_cast<float>(c.rate), c.channels, 257}, backend);
        if (!check(loaded.pipeline != nullptr, loaded.error) ||
            !check(loaded.warnings.empty() && loaded.pipeline->latencyFrames() == 0 &&
                       loaded.pipeline->activePluginCount() == 1 &&
                       loaded.pipeline->presetEntries()[0].state == pipetune::PresetEntryState::enabled,
                   "Rhythm must execute even with clicks and displays disabled")) return false;
        const auto repeats = click && c.rate == 48000 ? 2u : 1u;
        for (auto repeat = 0u; repeat < repeats; ++repeat) {
          if (repeat != 0 && !check(loaded.pipeline->reset() == pipetune::ProcessStatus::ok,
                                    "Rhythm reset failed")) return false;
          const auto frames = c.rate * (click ? 20u : 2u) + 13u;
          auto onsets = std::vector<double>{};
          auto lastChanged = -1.0;
          for (auto start = 0u; start < frames;) {
            const auto count = std::min(repeat == 0 ? 257u : 113u, frames - start);
            auto audio = std::vector<float>(std::size_t{c.channels} * count);
            for (auto ch = 0u; ch < c.channels; ++ch)
              for (auto i = 0u; i < count; ++i)
                audio[ch * count + i] = start + i < c.rate / 2u ? 0.0F :
                    table[(start + i - c.rate / 2u) % c.rate];
            const auto input = audio;
            if (!check(loaded.pipeline->process(audio, c.channels, count,
                           start / static_cast<double>(c.rate)) == pipetune::ProcessStatus::ok,
                       "Rhythm processing failed")) return false;
            for (auto i = 0u; i < count; ++i) {
              const auto added = audio[c.first * count + i] - input[c.first * count + i];
              for (auto ch = 0u; ch < c.channels; ++ch) {
                const auto selected = click && c.rate != 64000 && ch >= c.first && ch < c.first + c.width;
                if (!check(std::isfinite(audio[ch * count + i]) &&
                               (selected ? audio[ch * count + i] == audio[c.first * count + i] :
                                           audio[ch * count + i] == input[ch * count + i]),
                           "clicks must match on selected channels and leave all other PCM unchanged")) return false;
              }
              if (click && c.rate == 48000) {
                if (repeat == 0) {
                  if (c.mode == "band") bandClicks.push_back(added);
                  else if (!check(start + i < bandClicks.size() &&
                                      std::abs(bandClicks[start + i] - added) < 1e-6F,
                                  "display mode must not change metronome PCM")) return false;
                }
                if (repeat == 0) reference.push_back(added);
                else if (!check(std::abs(reference[start + i] - added) < 1e-6F,
                                 "reset must reproduce detection and clicks across block boundaries")) return false;
              }
              if (std::abs(added) > 1e-6F) {
                const auto time = (start + i) / static_cast<double>(c.rate);
                if (lastChanged < 0 || time - lastChanged > 0.07) onsets.push_back(time);
                lastChanged = time;
              }
            }
            start += count;
          }
          if (click && c.rate != 64000) {
            std::cout << "Rhythm rate=" << c.rate << " channels=" << c.channels << " route=" << c.selection
                      << " mode=" << c.mode << " reset=" << repeat << " clicks=" << onsets.size() << std::endl;
            if (!check(onsets.size() >= 20, "a steady groove must produce detected-beat clicks")) return false;
            for (auto i = std::size_t{1}; i < onsets.size(); ++i)
              if (onsets[i - 1] >= 8.0 &&
                  !check(std::abs(onsets[i] - onsets[i - 1] - 0.5) < 0.03,
                         "established clicks must follow the 120 BPM input")) return false;
          } else if (!check(onsets.empty(), "click-off and unsupported sample rates must preserve PCM without clicks")) return false;
        }
      }
    }
  }
  return true;
}

static bool testSilenceRecovery(const std::filesystem::path &path) {
  constexpr auto rate = 48000u;
  constexpr auto blockFrames = 257u;
  const auto table = groove(rate);
  struct Gap { const char *name; std::uint32_t frames; float sample; const char *mode; };
  const auto gaps = std::array{
      Gap{"short digital silence", 9600, 0.0F, "band"},
      Gap{"short digital silence", 9600, 0.0F, "drums"},
      Gap{"long digital silence", 96000, 0.0F, "drums"},
      Gap{"quiet nonzero signal", 96000, 1e-10F, "band"}};
  const auto backends = pipetune::discoverDspBackends();
  for (const auto &backend : {backends.scalar.backend, backends.simd.backend}) {
    for (const auto &gap : gaps) {
      {
        auto file = std::ofstream(path);
        file << "{\"pipeline\":[{\"name\":\"Rhythm Analyzer\",\"parameters\":{"
             << "\"mn\":100,\"mx\":140,\"ck\":true,\"dm\":\"" << gap.mode << "\"}}]}";
      }
      auto loaded = pipetune::loadDspPipeline(path, {rate, 2, blockFrames}, backend);
      if (!check(loaded.pipeline != nullptr && loaded.warnings.empty(), loaded.error)) return false;
      auto position = 0u;
      for (auto phase = 0u; phase < 3u; ++phase) {
        const auto frames = phase == 0u ? rate * 20u : phase == 1u ? gap.frames : rate * 12u;
        auto onsets = std::vector<double>{};
        auto lastChanged = -1.0;
        // Process the quiet interval directly so the host's idle policy cannot
        // conceal Rd6's own digital-silence handling and subsequent recovery.
        for (auto start = 0u; start < frames;) {
          const auto count = std::min(blockFrames, frames - start);
          auto audio = std::vector<float>(count * 2u);
          for (auto i = 0u; i < count; ++i)
            audio[i] = audio[count + i] = phase == 1u ? gap.sample : table[(start + i) % rate];
          const auto input = audio;
          if (!check(loaded.pipeline->process(audio, 2, count, position / static_cast<double>(rate)) ==
                         pipetune::ProcessStatus::ok, "Rhythm silence/recovery processing failed")) return false;
          for (auto i = 0u; i < count; ++i) {
            if (!check(std::isfinite(audio[i]) && audio[i] == audio[count + i],
                       "Rhythm recovery must keep both channels finite and aligned")) return false;
            if (std::abs(audio[i] - input[i]) > 1e-6F) {
              const auto time = (start + i) / static_cast<double>(rate);
              if (lastChanged < 0 || time - lastChanged > 0.07) onsets.push_back(time);
              lastChanged = time;
            }
          }
          start += count;
          position += count;
        }
        if (phase != 1u) {
          if (!check(onsets.size() >= (phase == 0u ? 20u : 12u),
                     "a groove must establish and recover detected-beat clicks after every quiet interval"))
            return false;
          for (auto i = std::size_t{1}; i < onsets.size(); ++i)
            if (onsets[i - 1u] >= 8.0 &&
                !check(std::abs(onsets[i] - onsets[i - 1u] - 0.5) < 0.03,
                       "recovered clicks must follow the input's 120 BPM")) return false;
          std::cout << "Rhythm " << gap.name << " mode=" << gap.mode << " phase=" << phase
                    << " firstClick=" << onsets.front() << " clicks=" << onsets.size() << '\n';
        }
      }
    }
  }
  return true;
}

int main() {
  const auto directory = std::filesystem::temp_directory_path() /
      ("pipetune-rhythm-test-" + std::to_string(static_cast<long long>(getpid())));
  std::filesystem::create_directories(directory);
  const auto passed = testClicks(directory / "rhythm.effetune_preset") &&
      testSilenceRecovery(directory / "rhythm-recovery.effetune_preset");
  std::filesystem::remove_all(directory);
  return passed ? 0 : 1;
}
