/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include <pipetune/control_protocol.h>
#include <pipetune/dsp_pipeline.h>
#include "preparation_generation.h"
#include "dsp_pipeline_edit.h"
#include "asset_file.h"
#include "ir_asset_loader.h"
#include "sfz_asset_loader.h"
#include "room_asset_loader.h"
#include "preparation_dispatcher.h"
#include "preparation_termination.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <unistd.h>

static bool check(bool condition, const char *message) {
  if (!condition) std::cerr << message << '\n';
  return condition;
}

static bool testPreparationDiagnostics(const std::filesystem::path &directory) {
  const auto preset = directory / "empty.effetune_preset";
  std::ofstream(preset) << R"({"pipeline":[{"name":"IR Reverb","parameters":{}}]})";
  const auto loaded = pipetune::loadDspPipeline(preset, {48000, 2, 128},
      {.measurementDirectory = directory / "measurements", .effetuneDirectory = directory});
  if (!check(loaded.pipeline != nullptr, loaded.error.c_str())) return false;
  const auto entries = loaded.pipeline->presetEntries();
  return check(loaded.pipeline->activePluginCount() == 1 &&
                   entries.size() == 1 && entries[0].state == pipetune::PresetEntryState::enabled,
               "an unassigned IR must remain an active unloaded DSP") &&
         check(loaded.warnings.size() == 1 &&
                   loaded.warnings[0].state == pipetune::PresetEntryState::enabled &&
                   entries[0].diagnostics == std::vector<std::string>{loaded.warnings[0].reason},
               "an active unassigned IR must retain its preparation diagnostic");
}

static bool testFailedDependencies(const std::filesystem::path &directory) {
  const auto preset = directory / "missing.effetune_preset";
  std::ofstream(preset) << R"({"pipeline":[{"name":"IR Reverb","parameters":{"ir":"000000000000000000000000"}}]})";
  const auto context = pipetune::PipelineLoadContext{
      .measurementDirectory = directory / "measurements", .effetuneDirectory = directory};
  const auto index = directory / "ir-library" / "index.json";
  const auto original = directory / "ir-library" / "000000000000000000000000.wav";
  const auto missingIndex = pipetune::loadDspPipeline(preset, {48000, 2, 128}, context);
  const auto indexRetained = check(missingIndex.pipeline == nullptr && !missingIndex.error.empty() &&
      missingIndex.dependencyFiles == std::vector<std::filesystem::path>{index},
      "a failed load must retain the missing registry for recovery monitoring");
  std::filesystem::create_directories(index.parent_path());
  std::ofstream(index) << R"({"version":1,"entries":{"000000000000000000000000":{"irId":"000000000000000000000000","composition":"single","originals":[{"role":"single","fileName":"missing.wav","storageName":"000000000000000000000000.wav","sha256":"0000000000000000000000000000000000000000000000000000000000000000","byteLength":44}],"bytes":44}}})";
  const auto missingOriginal = pipetune::loadDspPipeline(preset, {48000, 2, 128}, context);
  const auto sourceRetained = check(missingOriginal.pipeline == nullptr && !missingOriginal.error.empty() &&
      missingOriginal.dependencyFiles == std::vector<std::filesystem::path>{index, original},
      "a failed load must retain both the registry and missing original");
  std::ofstream(preset) << R"({"pipeline":[{"name":"IR Reverb","enabled":false,"parameters":{"ir":"000000000000000000000000"}}]})";
  const auto disabled = pipetune::loadDspPipeline(preset, {48000, 2, 128}, context);
  return check(disabled.pipeline != nullptr && disabled.warnings.empty() && disabled.dependencyFiles.empty(),
               "a disabled IR must not resolve or observe its missing original") && indexRetained && sourceRetained;
}

static bool testPublishedDiagnostics() {
  auto status = pipetune::ControlRuntimeStatus{};
  status.processingMode = pipetune::ProcessingMode::preset;
  status.dspActivity = pipetune::DspActivity::active;
  status.activePreset = "/tmp/diagnostics.effetune_preset";
  status.dspSampleRate = 48000;
  status.activePluginCount = 1;
  status.presetEntries = {{"IR Reverb", pipetune::PresetEntryState::enabled, {"No IR is assigned"}}};
  const auto warnings = std::vector<pipetune::ControlWarning>{
      {0, "IR Reverb", "No IR is assigned", pipetune::PresetEntryState::enabled}};
  auto correct = true;
  for (const auto event : {false, true}) {
    const auto encoded = event ? pipetune::makeControlStatusEvent(status) :
                                 pipetune::makeControlSuccessResponse(status, warnings);
    const auto decoded = pipetune::parseControlResponse(encoded);
    correct = check(decoded.valid && decoded.status.presetEntries == status.presetEntries,
                    "status replies and publications must retain active preparation diagnostics") && correct;
    if (!event) correct = check(decoded.warnings.size() == 1 &&
        decoded.warnings[0].state == pipetune::PresetEntryState::enabled,
        "control replies must distinguish active warnings from omitted nodes") && correct;
  }
  return correct;
}

static std::filesystem::path writeSharedIrPreset(const std::filesystem::path &directory, unsigned channels = 1) {
  auto wave = std::vector<std::uint8_t>(44 + 512 * sizeof(float));
  const auto put = [&wave](std::size_t offset, std::uint32_t value, std::size_t count) {
    for (auto byte = std::size_t{0}; byte < count; ++byte)
      wave[offset + byte] = static_cast<std::uint8_t>(value >> (8 * byte));
  };
  for (const auto &[offset, text] : std::array{std::pair{0u, "RIFF"}, std::pair{8u, "WAVE"},
                                           std::pair{12u, "fmt "}, std::pair{36u, "data"}})
    std::copy_n(text, 4, wave.begin() + offset);
  put(4, wave.size() - 8, 4); put(16, 16, 4); put(20, 3, 2); put(22, channels, 2);
  put(24, 48000, 4); put(28, 48000 * 4 * channels, 4); put(32, 4 * channels, 2); put(34, 32, 2);
  put(40, wave.size() - 44, 4); put(44, std::bit_cast<std::uint32_t>(1.0F), 4);
  const auto digest = pipetune::assetSha256(wave);
  const auto id = digest.substr(0, 24);
  const auto library = directory / "ir-library";
  std::filesystem::create_directories(library);
  std::ofstream(library / (id + ".wav"), std::ios::binary).write(
      reinterpret_cast<const char *>(wave.data()), wave.size());
  std::ofstream(library / "index.json") << "{\"version\":1,\"entries\":{\"" << id <<
      "\":{\"irId\":\"" << id << "\",\"composition\":\"single\",\"bytes\":" << wave.size() <<
      ",\"originals\":[{\"role\":\"single\",\"fileName\":\"impulse.wav\",\"storageName\":\"" << id <<
      ".wav\",\"sha256\":\"" << digest << "\",\"byteLength\":" << wave.size() << "}]}}}";
  const auto preset = directory / "shared.effetune_preset";
  const auto node = "{\"name\":\"IR Reverb\",\"parameters\":{\"ir\":\"" + id + "\"}}";
  std::ofstream(preset) << "{\"pipeline\":[" << node << ',' << node << "]}";
  return preset;
}

static bool testVirtualSpeakerChanges(const std::filesystem::path &directory) {
  const auto path = directory / "virtual.effetune_preset";
  const auto options = pipetune::PipelineBuildOptions{48000, 2, 128};
  std::ofstream(path) << R"([{"nm":"Speaker Virtualizer","hd":"ku100"}])";
  auto initial = pipetune::loadDspPipeline(path, options);
  if (!check(initial.pipeline && initial.pipeline->latencyFrames() == 288, "prepare virtual speakers")) return false;
  auto slot = pipetune::DspPipelineSlot(std::move(initial.pipeline));
  for (auto angle : {40, 20, 60}) {
    std::ofstream(path) << R"([{"nm":"Speaker Virtualizer","hd":"kemar","rm":35,"lt":"256","sa":)" << angle << "}]";
    auto edit = pipetune::DspPipelineEdit(slot);
    if (!check(pipetune::runPreparation<bool>([&] { return edit.prepare({}, path, {}); }) &&
               edit.commit(slot, {}, {}) && slot.activeLatencyFrames() == 416,
               "each change must update the virtual speakers and their latency")) return false;
  }
  const auto fresh = pipetune::loadDspPipeline(path, options);
  if (!check(fresh.pipeline && fresh.pipeline->latencyFrames() == 416, "reload the latest speaker settings")) return false;
  auto peak = 0.0F;
  for (unsigned n = 0; n < 512; ++n) {
    auto block = std::array<float, 256>{};
    if (n == 384) block[0] = 1;
    auto reference = block;
    if (slot.process(block, 2, 128, n / 375.0) != pipetune::ProcessStatus::ok ||
        fresh.pipeline->process(reference, 2, 128, n / 375.0) != pipetune::ProcessStatus::ok) return false;
    for (std::size_t i = 0; i < block.size(); ++i) {
      peak = std::max(peak, std::abs(block[i]));
      if (!check(std::abs(block[i] - reference[i]) < 0.0002F, "last edit must match fresh playback")) return false;
    }
  }
  return check(peak > 0.01F, "updated responses must be audible");
}

static bool testRoomTuningReload(const std::filesystem::path &directory) {
  const auto path = writeSharedIrPreset(directory, 2);
  auto source = std::filesystem::path{};
  for (const auto &file : std::filesystem::directory_iterator(directory / "ir-library"))
    if (file.path().extension() == ".wav") source = file.path();
  const auto preset = R"([{"nm":"Room Tuning Reverb","de":false,"ir":")" + source.stem().string() + R"("}])";
  std::ofstream(path) << preset;
  auto loaded = pipetune::loadDspPipeline(path, {48000, 2, 128},
      pipetune::PipelineLoadContext{directory / "measurements", directory});
  if (!check(loaded.pipeline && loaded.pipeline->latencyFrames() == 128, "load a registered room")) return false;
  auto slot = pipetune::DspPipelineSlot(std::move(loaded.pipeline));
  std::filesystem::remove(source);
  auto missing = pipetune::DspPipelineEdit(slot);
  if (!check(!pipetune::runPreparation<bool>([&] { return missing.prepare({}, path, {}); }),
             "reject a missing room IR")) return false;
  auto impulse = std::array<float, 256>{};
  impulse[0] = 1;
  if (slot.process(impulse, 2, 128, 0) != pipetune::ProcessStatus::ok) return false;
  impulse.fill(0);
  if (!check(slot.process(impulse, 2, 128, 128.0 / 48000) == pipetune::ProcessStatus::ok &&
             std::abs(impulse[0] - 1) < 0.0002F, "the previous room must remain audible")) return false;
  writeSharedIrPreset(directory, 2);
  std::ofstream(path) << preset;
  std::ofstream(directory / "ir-library" / "index.json", std::ios::app) << " ";
  auto restored = pipetune::DspPipelineEdit(slot);
  return check(pipetune::runPreparation<bool>([&] { return restored.prepare({}, path, {}); }) &&
               restored.commit(slot, {}, {}), "reload the restored room");
}

static bool testIrEditPreservesTail(const std::filesystem::path &directory) {
  const auto path = writeSharedIrPreset(directory);
  const auto id = std::filesystem::directory_iterator(directory / "ir-library");
  auto response = std::string{};
  for (const auto &file : id)
    if (file.path().extension() == ".wav") response = file.path().stem().string();
  const auto chain = [](const std::string &ir) {
    return R"([{"nm":"FDN Reverb","ch":"R","rt":2,"dm":0,"wm":100,"md":0},{"nm":"IR Reverb","ch":"L","cr":"full","lt":0,"de":false,"dw":0,"ir":")" + ir + R"("}])";
  };
  std::ofstream(path) << chain("");
  const auto context = pipetune::PipelineLoadContext{directory / "measurements", directory};
  const auto options = pipetune::PipelineBuildOptions{48000, 2, 128};
  auto initial = pipetune::loadDspPipeline(path, options, context);
  auto reference = pipetune::loadDspPipeline(path, options, context);
  if (!check(initial.pipeline && reference.pipeline, initial.error.c_str())) return false;
  auto slot = pipetune::DspPipelineSlot(std::move(initial.pipeline));
  auto tail = 0.0;
  auto peak = 0.f;
  for (auto block = 0u; block < 220u; ++block) {
    if (block == 60) {
      std::ofstream(path) << chain(response);
      auto edit = pipetune::DspPipelineEdit(slot);
      if (!check(pipetune::runPreparation<bool>([&] { return edit.prepare({}, path, {}); }), "prepare new IR") ||
          !check(edit.commit(slot, {}, {}), "activate new IR in place")) return false;
    }
    auto pcm = std::array<float, 256>{};
    if (block == 0) pcm[128] = 1;
    if (block == 180) pcm[0] = 1;
    auto expected = pcm;
    if (!check(reference.pipeline->process(expected, 2, 128, block / 375.0) == pipetune::ProcessStatus::ok &&
               slot.process(pcm, 2, 128, block / 375.0) == pipetune::ProcessStatus::ok, "render IR edit")) return false;
    if (block >= 60) {
      for (auto i = 128u; i < pcm.size(); ++i) {
        if (!check(pcm[i] == expected[i], "loading IR on L must preserve the reverb tail on R")) return false;
        tail += double{pcm[i]} * pcm[i];
      }
    }
    if (block >= 180) for (auto i = 0u; i < 128; ++i) peak = std::max(peak, std::abs(pcm[i]));
  }
  if (!check(tail > 1e-6 && peak > 0.01f, "the original tail and new wet response must both be audible")) return false;
  const auto active = slot.recipe();
  const auto source = directory / "ir-library" / (response + ".wav");
  std::ofstream(source) << "broken";
  auto invalid = pipetune::DspPipelineEdit(slot);
  if (!check(!pipetune::runPreparation<bool>([&] { return invalid.prepare({}, path, {}); }) &&
             slot.recipe() == active, "a corrupt dependency must leave the active IR unchanged")) return false;
  auto impulse = std::array<float, 256>{};
  impulse[0] = 1;
  if (!check(slot.process(impulse, 2, 128, 1) == pipetune::ProcessStatus::ok &&
             std::abs(impulse[0]) > 0.01f, "the resident response must remain audible after rejection")) return false;
  writeSharedIrPreset(directory);
  std::ofstream(path) << chain(response);
  std::ofstream(directory / "ir-library" / "index.json", std::ios::app) << " ";
  auto repaired = pipetune::DspPipelineEdit(slot);
  if (!check(pipetune::runPreparation<bool>([&] { return repaired.prepare({}, path, {}); }) &&
             repaired.commit(slot, {}, {}), "reload the repaired dependency with unchanged recipe")) return false;
  auto clear = pipetune::DspPipelineEdit(slot);
  const auto remote = std::make_shared<const std::string>(chain(""));
  return check(pipetune::runPreparation<bool>([&] { return clear.prepare(remote, {}, {}); }) &&
      clear.commit(slot, {}, {}) && slot.recipe() == remote && slot.dependencyFiles().empty() &&
      !slot.presetEntries()[1].diagnostics.empty(), "clearing the IR must drop its watches and report unassignment");
}

static bool testFilterEdits(const std::filesystem::path &directory) {
  const auto root = directory / "measurements";
  std::filesystem::create_directories(root);
  std::ofstream(root / "room.json") << R"({"id":"room","averageFrequencyResponse":[[20,0],[1000,6],[20000,0]]})";
  for (const auto *ear : {"left", "right"}) {
    std::ofstream(root / (std::string(ear) + ".json")) << R"({"id":")" << ear <<
        R"(","outputChannels":["left","right"],"points":[{"pointId":0,"channels":[)"
        R"({"channel":"left","irId":0,"ir":{"stored":true}},{"channel":"right","irId":1,"ir":{"stored":true}}]}],)"
        R"("impulseResponses":[{"measurementId":")" << ear <<
        R"(","pointId":0,"channel":"left","data":"AACAPwAAAAA=","sampleRate":48000,"trimStartSamples":0,)"
        R"("onsetIndex":0,"outputTimeReference":"audio-context"},{"measurementId":")" << ear <<
        R"(","pointId":1,"channel":"right","data":"AAAAPwAAAAA=","sampleRate":48000,"trimStartSamples":0,)"
        R"("onsetIndex":0,"outputTimeReference":"audio-context"}]})";
  }
  for (const auto *name : {"first", "second"})
    std::ofstream(root / (std::string(name) + ".json")) << R"({"id":")" << name <<
        R"(","speakerModel":{"channels":[{"index":0}]}})";
  const auto path = directory / "filter.effetune_preset";
  const auto context = pipetune::PipelineLoadContext{root, directory};
  struct Pair {
    const char *name;
    const char *common;
    const char *before;
    const char *after;
    std::uint32_t channels = 2;
  };
  const auto cases = std::array{
      Pair{"Room EQ", R"("ms":"room","lt":128,"pm":"lin","tp":8192)", R"("ca":50)", R"("ca":100)"},
      Pair{"Headphone EQ", R"("tp":8192,"lt":0)", R"("ga2":0)", R"("ga2":6)"},
      Pair{"Crosstalk Cancellation", R"("ll":"left::ch=left","lr":"right::ch=left","rl":"left::ch=right","rr":"right::ch=right","tp":1024,"lt":"128")",
          R"("rg":10)", R"("rg":12)"},
      Pair{"Distortion Correction", R"("fl":"Short")", R"("ms":"first")", R"("ms":"second")"},
      Pair{"5Band FIR PEQ", R"("lt":"0","pm":"min","tp":8192,"f2":1000,"t2":"pk","e2":true)", R"("g2":0)", R"("g2":6)"},
      Pair{"FIR Crossover", R"("lt":"0","bc":2,"pm":"min","tp":8192,"s1":-48)", R"("f1":400)", R"("f1":1200)", 4},
      Pair{"FIR Crossover", R"("lt":"128","bc":2,"pm":"lin")", R"("tp":8192)", R"("tp":512)", 4},
      Pair{"FIR Crossover", R"("lt":"128","bc":2,"pm":"lin")", R"("tp":512)", R"("tp":8192)", 4},
      Pair{"Group Delay EQ", R"("lt":"0","tp":4096)", R"("d7":-1)", R"("d7":2)"},
      Pair{"Group Delay PEQ", R"("lt":"0","tp":4096,"t0":"pk","f0":1000,"q0":1,"e0":true)", R"("d0":-1)", R"("d0":1)"},
      Pair{"Group Delay EQ", R"("lt":"0","tp":4096)", R"("d7":0)", R"("d7":2)"},
      Pair{"Group Delay PEQ", R"("lt":"0","tp":4096,"t0":"pk","f0":1000,"q0":1,"e0":true)", R"("d0":0)", R"("d0":1)"},
      Pair{"Bass Management", R"("ph":"Linear","tp":"8192","su":2,"ro":[1,3],"rt":[2])", R"("fc":[80])", R"("fc":[120])"}};
  auto passed = true;
  for (const auto &pair : cases) {
    const auto write = [&](const char *parameters) {
      std::ofstream(path) << R"([{"nm":")" << pair.name << R"(","ch":"All",)" << pair.common << ',' << parameters << "}]";
    };
    const auto options = pipetune::PipelineBuildOptions{48000, pair.channels, 256};
    write(pair.before);
    auto initial = pipetune::loadDspPipeline(path, options, context);
    write(pair.after);
    auto reference = pipetune::loadDspPipeline(path, options, context);
    if (!initial.pipeline || !reference.pipeline || reference.pipeline->activePluginCount() != 1 ||
        initial.pipeline->activePluginCount() != 1) {
      std::cerr << pair.name << " fixture: " << initial.error << reference.error << '\n';
      return false;
    }
    auto slot = pipetune::DspPipelineSlot(std::move(initial.pipeline));
    if (std::string_view(pair.name) == "Room EQ") {
      const auto free = [] { return pipetune::availableAssetMemoryBytes(pipetune::kDefaultAssetMemoryBytes); };
      const auto available = free();
      const auto active = slot.recipe();
      {
        const auto pressure = pipetune::AssetMemoryReservation(available - 1, pipetune::kDefaultAssetMemoryBytes);
        auto refused = pipetune::DspPipelineEdit(slot);
        if (!check(!pipetune::runPreparation<bool>([&] { return refused.prepare({}, path, {}); }),
                   "an edit must share the running pipeline's memory limit")) return false;
      }
      {
        auto pending = pipetune::DspPipelineEdit(slot);
        if (!check(pipetune::runPreparation<bool>([&] { return pending.prepare({}, path, {}); }) && free() < available,
                   "a prepared replacement must be charged alongside the resident filter")) return false;
        auto source = cardio::cancellation_source{};
        source.cancel();
        try {
          pending.commit(slot, {}, source.get_cancellation());
          return check(false, "a canceled replacement must not reach the engine");
        } catch (const cardio::canceled_exception &) {}
      }
      auto audio = std::array<float, 512>{};
      if (!check(free() == available && slot.recipe() == active &&
          slot.process(audio, 2, 256, 0) == pipetune::ProcessStatus::ok,
          "rejected and canceled edits must release the candidate and keep playing")) return false;
    }
    auto edit = pipetune::DspPipelineEdit(slot);
    if (!pipetune::runPreparation<bool>([&] { return edit.prepare({}, path, {}); }) ||
        !edit.commit(slot, {}, {})) {
      std::cerr << "expected in-place filter change for " << pair.name << '\n';
      passed = false;
      continue;
    }
    auto energy = 0.0, difference = 0.0;
    for (auto block = 0; block < 192; ++block) {
      auto actual = std::vector<float>(pair.channels * 256);
      if (block == 128) actual[0] = 1;
      auto expected = actual;
      if (!check(slot.process(actual, pair.channels, 256, block / 187.5) == pipetune::ProcessStatus::ok &&
                 reference.pipeline->process(expected, pair.channels, 256, block / 187.5) == pipetune::ProcessStatus::ok,
                 "render edited and new filters")) return false;
      for (auto i = 0u; i < actual.size(); ++i) {
        const double reference = expected[i];
        const auto delta = actual[i] - reference;
        energy += reference * reference;
        difference += delta * delta;
      }
    }
    if (!(energy > 0 && difference < 1e-8 && slot.activeLatencyFrames() == reference.pipeline->latencyFrames())) {
      std::cerr << pair.name << " impulse mismatch: energy=" << energy << " error=" << difference << '\n';
      passed = false;
    }
  }
  return passed;
}

static bool testLiveCompensation(const std::filesystem::path &directory) {
  const auto path = writeSharedIrPreset(directory);
  auto id = std::string{};
  for (const auto &file : std::filesystem::directory_iterator(directory / "ir-library"))
    if (file.path().extension() == ".wav") id = file.path().stem().string();
  const auto chain = [&](int latency, bool split) {
    return R"([{"nm":"IR Reverb","ch":"L","cr":"full","de":false,"dw":0,"ir":")" + id +
        R"(","lt":)" + std::to_string(latency) + (split ? R"(,"ob":1})" : "}") +
        R"(,{"nm":"Volume","ch":"R","vl":0},{"nm":"Volume","ch":"L","vl":0)" +
        (split ? R"(,"ib":1})" : "}") + R"(,{"nm":"Volume","vl":0}])";
  };
  std::ofstream(path) << chain(0, false);
  const auto context = pipetune::PipelineLoadContext{directory / "measurements", directory};
  auto loaded = pipetune::loadDspPipeline(path, {48000, 2, 128}, context);
  if (!check(loaded.pipeline != nullptr, loaded.error.c_str())) return false;
  auto slot = pipetune::DspPipelineSlot(std::move(loaded.pipeline));
  for (const auto &[latency, split] : std::array{std::pair{128, false}, std::pair{128, true},
                                               std::pair{256, true}, std::pair{0, true}}) {
    auto edit = pipetune::DspPipelineEdit(slot);
    auto recipe = std::make_shared<const std::string>(chain(latency, split));
    if (!check(pipetune::runPreparation<bool>([&] { return edit.prepare(recipe, {}, {}); }) &&
               edit.commit(slot, {}, {}) && slot.activeLatencyFrames() == static_cast<unsigned>(latency),
               "publish the compensated latency of the new IR and its route")) return false;
    auto peaks = std::array<int, 2>{};
    for (auto block = 0; block < 48; ++block) {
      auto pcm = std::array<float, 256>{};
      // A send adds the direct signal back at its destination.
      if (block == 40) pcm[0] = pcm[128] = 1;
      if (!check(slot.process(pcm, 2, 128, block / 375.0) == pipetune::ProcessStatus::ok,
                 "render the compensated path")) return false;
      for (auto i = 0; i < 256; ++i) if (std::abs(pcm[i]) > 0.25f) {
        if (!check((block - 40) * 128 + i % 128 == latency,
                   "left and right must meet exactly at the reported DSP latency")) return false;
        ++peaks[i / 128];
      }
    }
    if (!check(peaks[0] == 1 && peaks[1] == 1, "both channels must reach the merge once")) return false;
  }
  return true;
}

static bool testInterruptedEdits(const std::filesystem::path &directory) {
  const auto path = writeSharedIrPreset(directory);
  auto id = std::string{};
  for (const auto &file : std::filesystem::directory_iterator(directory / "ir-library"))
    if (file.path().extension() == ".wav") id = file.path().stem().string();
  const auto chain = [&](int delay) {
    return std::make_shared<const std::string>(
        R"([{"nm":"IR Reverb","cr":"full","de":false,"dw":0,"ir":")" + id +
        R"(","lt":)" + std::to_string(delay) + R"(},{"nm":"Volume","vl":0}])");
  };
  std::ofstream(path) << *chain(0);
  const auto context = pipetune::PipelineLoadContext{directory / "measurements", directory};
  auto loaded = pipetune::loadDspPipeline(path, {48000, 2, 128}, context);
  if (!check(loaded.pipeline != nullptr, loaded.error.c_str())) return false;
  auto slot = pipetune::DspPipelineSlot(std::move(loaded.pipeline));
  const auto original = slot.recipe();
  const auto prepare = [&](pipetune::DspPipelineEdit &edit, int delay) {
    return pipetune::runPreparation<bool>([&] { return edit.prepare(chain(delay), {}, {}); });
  };
  // The request can be canceled while control is waiting for the owner.
  struct Stop {
    pipetune::PreparationGeneration requests;
    unsigned turn = 0;
  };
  auto stop = Stop{};
  const auto ticket = stop.requests.begin();
  const auto owner = pipetune::DspOwner{&stop, [](void *context, pipetune::DspOwner::Task task, void *data) {
    auto &state = *static_cast<Stop *>(context);
    if (++state.turn == 2) state.requests.shutdown();
    task(data);
    return true;
  }, &stop.requests, ticket.generation};
  auto interrupted = pipetune::DspPipelineEdit(slot);
  if (!check(prepare(interrupted, 256), "prepare the interrupted edit")) return false;
  try {
    interrupted.commit(slot, owner, ticket.source.get_cancellation());
    return check(false, "shutdown at the publication boundary must cancel an already prepared edit");
  } catch (const cardio::canceled_exception &) {}
  if (!check(slot.recipe() == original && slot.activeLatencyFrames() == 0,
             "shutdown before publication must keep the original latency and recipe")) return false;

  auto stale = pipetune::DspPipelineEdit(slot);
  if (!check(prepare(stale, 256), "prepare before a device transition")) return false;
  auto replacement = pipetune::loadDspPipeline(path, {96000, 2, 128}, context);
  if (!check(replacement.pipeline != nullptr, replacement.error.c_str())) return false;
  slot.stageReplacement(std::move(replacement.pipeline));
  auto staged = pipetune::DspPipelineEdit(slot);
  if (!check(!prepare(staged, 128), "do not edit a staged device configuration")) return false;
  slot.rollbackStaged();
  if (!check(!stale.commit(slot, {}, {}), "an edit must not cross a rolled back rate transition")) return false;

  auto audio = std::array<float, 256>{};
  const auto policy = pipetune::DspIdlePolicy{100};
  for (auto block = 0; block < 45; ++block)
    slot.processWithIdle(audio, 2, 128, block / 375.0, policy);
  if (!check(slot.processWithIdle(audio, 2, 128, 1, policy).activity == pipetune::DspActivity::sleeping,
             "suspend DSP before applying an edit")) return false;
  auto older = pipetune::DspPipelineEdit(slot), newer = pipetune::DspPipelineEdit(slot);
  if (!check(prepare(older, 512) && prepare(newer, 256) && newer.commit(slot, {}, {}) &&
             !older.commit(slot, {}, {}) && slot.activeLatencyFrames() == 256 &&
             slot.processWithIdle(audio, 2, 128, 2, policy).activity == pipetune::DspActivity::sleeping,
             "only the latest sleeping edit may be heard on wake")) return false;
  slot.setMasterBypass(true);
  auto bypassed = pipetune::DspPipelineEdit(slot);
  audio[0] = 1;
  if (!check(prepare(bypassed, 128) && bypassed.commit(slot, {}, {}) &&
             slot.processWithIdle(audio, 2, 128, 3, policy).activity == pipetune::DspActivity::bypassed &&
             audio[0] == 1 && *slot.recipe() == *chain(128) && slot.activeLatencyFrames() == 128,
             "a stopped edit must finish without waking or canceling bypass")) return false;
  slot.setMasterBypass(false);
  for (auto block = 0; block < 20; ++block) {
    audio.fill(0);
    if (block == 0 || block == 17) audio[0] = 1;
    if (!check(slot.processWithIdle(audio, 2, 128, 4 + block / 375.0, policy).status == pipetune::ProcessStatus::ok,
               "resume the last accepted edit")) return false;
    if (block >= 17 && !check((std::abs(audio[0]) > 0.1) == (block == 18),
                              "wake must use the final 128-frame IR exactly once")) return false;
  }
  return true;
}

static bool testSharedPreparation(const std::filesystem::path &directory) {
  const auto preset = writeSharedIrPreset(directory);
  const auto context = pipetune::PipelineLoadContext{directory / "measurements", directory};
  auto loaded = pipetune::loadDspPipeline(preset, {48000, 2, 128}, context);
  if (!check(loaded.pipeline != nullptr, loaded.error.c_str())) return false;
  auto limited = context;
  limited.assetMemoryBytes = 1;
  const auto rejected = pipetune::loadDspPipeline(preset, {48000, 2, 128}, limited);
  const auto bounded = check(!rejected.pipeline && rejected.error.find("memory budget") != std::string::npos,
      "an asset must be rejected before preparation exceeds the combined memory budget");
  auto impulse = std::vector<float>(256);
  impulse[0] = 1;
  return check(loaded.pipeline->process(impulse, 2, 128, 0) == pipetune::ProcessStatus::ok &&
          loaded.pipeline->latencyFrames() == 256,
          "rejecting a replacement must retain the old pipeline and its latency") &&
      check(loaded.pipeline->activePluginCount() == 2 && loaded.pipeline->latencyFrames() == 256 &&
          loaded.cachedAssetCount == 1,
          "identical nodes must share prepared coefficients even when persistent caching is disabled") && bounded;
}

static bool testSharedSfzPreparation(const std::filesystem::path &directory) {
  auto original = std::filesystem::path{};
  for (const auto &entry : std::filesystem::directory_iterator(directory / "ir-library"))
    if (entry.path().extension() == ".wav") original = entry.path();
  if (original.empty()) return false;
  const auto definition = directory / "shared.sfz";
  const auto second = directory / "second.wav";
  std::filesystem::copy_file(original, second);
  std::ofstream(definition) << "<region> sample=ir-library/" << original.filename().string() <<
      " key=83 amp_veltrack=0\n<region> sample=second.wav key=83";
  const auto registry = directory / "sfz-references.json";
  std::ofstream(registry) << "[{\"id\":\"0123456789abcdef01234567\",\"name\":\"Shared\",\"root\":\"" <<
      directory.string() << "\",\"path\":\"" << definition.string() << "\"}]";
  const auto preset = directory / "shared-sfz.effetune_preset";
  const auto node = R"({"name":"SoundFont Note Player","parameters":{"sf":"0123456789abcdef01234567"}})";
  std::ofstream(preset) << "{\"pipeline\":[" << node << ',' << node << "]}";
  auto context = pipetune::PipelineLoadContext{directory / "measurements", directory};
  context.sfzMaximumBytes = 256 * 1024;
  auto loaded = pipetune::loadDspPipeline(preset, {48000, 2, 128}, context);
  if (!check(loaded.pipeline != nullptr, loaded.error.c_str())) return false;
  const auto dependencies = loaded.pipeline->dependencyFiles();
  return check(loaded.cachedAssetCount == 1 && loaded.pipeline->activePluginCount() == 2 &&
      loaded.warnings.empty(),
      "identical SFZ nodes must share a complete bank without a persistent cache") &&
      check(std::ranges::find(dependencies, second) != dependencies.end() &&
            std::ranges::find(dependencies, definition) != dependencies.end() &&
            std::ranges::find(dependencies, original) != dependencies.end() &&
            std::ranges::find(dependencies, registry) != dependencies.end(),
            "every SFZ source must remain a watched dependency");
}

static cardio::promise<bool> testAsyncSfzPreparation(const std::filesystem::path &directory) {
  const auto json = std::string(R"({"sf":"0123456789abcdef01234567"})");
  const auto document = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>(
      yyjson_read(json.data(), json.size(), 0), yyjson_doc_free);
  auto *parameters = yyjson_doc_get_root(document.get());
  const auto cache = pipetune::AssetCacheOptions{};
  auto cancel = cardio::cancellation_source{};
  auto first = pipetune::loadSfzAssetAsync(directory, parameters, 256 * 1024, cache, {}, pipetune::kDefaultAssetMemoryBytes);
  auto waiting = pipetune::loadSfzAssetAsync(directory, parameters, 256 * 1024, cache,
      cancel.get_cancellation(), pipetune::kDefaultAssetMemoryBytes);
  auto same = pipetune::loadSfzAssetAsync(directory, parameters, 256 * 1024, cache, {}, pipetune::kDefaultAssetMemoryBytes);
  cancel.cancel();
  auto canceled = false;
  try { static_cast<void>(co_await waiting); }
  catch (const cardio::canceled_exception &) { canceled = true; }
  const auto prepared = std::move(co_await first);
  const auto shared = std::move(co_await same);
  if (!check(canceled && prepared.error.empty() && prepared.prepared &&
      shared.prepared == prepared.prepared && shared.cacheHit,
      "SFZ preparation must survive cancellation of another queued reader")) co_return false;
  co_await pipetune::verifyAssetSnapshots(prepared.snapshots, {});
  std::ofstream(directory / "second.wav", std::ios::binary | std::ios::app) << 'x';
  auto changed = false;
  try { co_await pipetune::verifyAssetSnapshots(prepared.snapshots, {}); }
  catch (const std::runtime_error &) { changed = true; }
  co_return check(changed, "a source changed after SFZ preparation must prevent publication");
}

static cardio::promise<bool> testSfzGeneratorWorkingBudget(const std::filesystem::path &directory) {
  const auto root = directory / "generator-budget";
  std::filesystem::create_directories(root);
  const auto definition = root / "main.sfz";
  {
    auto source = std::ofstream(definition);
    for (auto offset = 0U; offset < 1024; ++offset)
      source << "<region> sample=*sine key=83 offset=" << offset << " end=2047\n";
  }
  std::ofstream(root / "sfz-references.json") <<
      "[{\"id\":\"123456789abcdef012345678\",\"name\":\"Generator budget\",\"root\":\"" <<
      root.string() << "\",\"path\":\"" << definition.string() << "\"}]";
  const auto json = std::string(R"({"sf":"123456789abcdef012345678"})");
  const auto document = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>(
      yyjson_read(json.data(), json.size(), 0), yyjson_doc_free);
  auto *parameters = yyjson_doc_get_root(document.get());
  const auto limited = std::move(co_await pipetune::loadSfzAssetAsync(root, parameters, 64 * 1024 * 1024,
      {}, {}, 82 * 1024 * 1024));
  if (!check(!limited.prepared && limited.error.find("too-large") != std::string::npos,
      "generator expansion must fit the reserved preparation budget before allocating a bank")) {
    std::cerr << "generator preparation: " << limited.error << " bytes=" <<
        (limited.prepared ? limited.prepared->asset.payload.size() : 0) << '\n';
    co_return false;
  }
  auto expected = std::vector<std::uint8_t>{};
  {
    const auto admitted = std::move(co_await pipetune::loadSfzAssetAsync(root, parameters, 64 * 1024 * 1024,
        {}, {}, 160 * 1024 * 1024));
    if (!check(admitted.prepared && admitted.error.empty(), admitted.error.c_str())) co_return false;
    expected = admitted.prepared->asset.payload;
  }
  const auto recovered = std::move(co_await pipetune::loadSfzAssetAsync(root, parameters, 64 * 1024 * 1024,
      {}, {}, 160 * 1024 * 1024));
  co_return check(recovered.prepared && recovered.error.empty() && recovered.prepared->asset.payload == expected,
      "rejected generator preparation must release its budget and preserve the complete rebuilt instrument");
}

static cardio::promise<bool> testAsyncSfzBankCandidates(const std::filesystem::path &directory) {
  const auto root = directory / "bank-candidate-instrument";
  const auto data = directory / "bank-candidate-data";
  std::filesystem::create_directories(root);
  std::filesystem::create_directories(data);
  const auto definition = root / "main.sfz";
  const auto unrelated = root / "a.bank.xml";
  const auto missing = root / "b.bank.xml";
  const auto selected = root / "z.bank.xml";
  const auto registry = data / "sfz-references.json";
  const auto preset = directory / "bank-candidate.effetune_preset";
  const auto id = std::string("fedcba9876543210fedcba98");
  std::ofstream(definition) << "<region> sample=$wave key=83 amp_veltrack=0";
  std::ofstream(unrelated) << "<Unrelated/>";
  std::ofstream(selected) << "<AriaBank><AriaElement path=\"main.sfz\"/>"
      "<Define name=\"$wave\" value=\"*sine\"/></AriaBank>";
  std::ofstream(registry) << "[{\"id\":\"" << id << "\",\"name\":\"Bank candidate\",\"root\":\"" <<
      root.string() << "\",\"path\":\"" << definition.string() <<
      "\",\"bankPaths\":[\"a.bank.xml\",\"b.bank.xml\",\"z.bank.xml\"]}]";
  std::ofstream(preset) << "{\"pipeline\":[{\"name\":\"SoundFont Note Player\",\"parameters\":{\"sf\":\"" <<
      id << "\"}}]}";
  const auto json = "{\"sf\":\"" + id + "\"}";
  const auto document = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>(
      yyjson_read(json.data(), json.size(), 0), yyjson_doc_free);
  auto *parameters = yyjson_doc_get_root(document.get());
  const auto cache = pipetune::AssetCacheOptions{};
  const auto prepare = [&]() {
    return pipetune::loadSfzAssetAsync(data, parameters, 1024 * 1024, cache, {},
        pipetune::kDefaultAssetMemoryBytes);
  };
  const auto first = std::move(co_await prepare());
  if (!check(first.prepared && first.error.empty(),
      "an ARIA bank define must prepare the registered SFZ")) co_return false;
  const auto snapshotFor = [](const pipetune::SfzAssetLoadResult &result, const std::filesystem::path &path) {
    return std::ranges::find(result.snapshots, path, &pipetune::AssetFileSnapshot::path);
  };
  const auto unrelatedSnapshot = snapshotFor(first, unrelated);
  const auto missingSnapshot = snapshotFor(first, missing);
  const auto selectedSnapshot = snapshotFor(first, selected);
  if (!check(unrelatedSnapshot != first.snapshots.end() && !unrelatedSnapshot->missing &&
      missingSnapshot != first.snapshots.end() && missingSnapshot->missing &&
      selectedSnapshot != first.snapshots.end() && !selectedSnapshot->missing &&
      std::ranges::find(first.files, unrelated) != first.files.end() &&
      std::ranges::find(first.files, missing) != first.files.end() &&
      std::ranges::find(first.files, selected) != first.files.end(),
      "all consulted bank candidates must be snapshotted and watched")) co_return false;
  co_await pipetune::verifyAssetSnapshots(first.snapshots, {});
  std::ofstream(unrelated) << "<StillUnrelated/>";
  auto changed = false;
  try { co_await pipetune::verifyAssetSnapshots(first.snapshots, {}); }
  catch (const std::runtime_error &) { changed = true; }
  if (!check(changed, "changing an unselected bank must invalidate a prepared candidate")) co_return false;
  const auto second = std::move(co_await prepare());
  if (!check(second.prepared && !second.cacheHit && second.prepared != first.prepared,
      "changing an unselected bank must prepare a new bank identity")) co_return false;
  std::ofstream(missing) << "<Unrelated/>";
  changed = false;
  try { co_await pipetune::verifyAssetSnapshots(second.snapshots, {}); }
  catch (const std::runtime_error &) { changed = true; }
  if (!check(changed, "appearance of a missing bank candidate must invalidate preparation")) co_return false;
  const auto third = std::move(co_await prepare());
  if (!check(third.prepared && !third.cacheHit && third.prepared != second.prepared,
      "appearance of a consulted bank must prepare a new bank identity")) co_return false;

  const auto backend = pipetune::loadDspBackend(pipetune::DspBackendKind::scalar);
  const auto context = pipetune::PipelineLoadContext{directory / "measurements", data};
  auto loaded = std::move(co_await pipetune::loadDspPipelineAsync(
      preset, {48000, 2, 128}, backend.backend, context, {}));
  if (!check(loaded.pipeline && std::ranges::find(loaded.pipeline->dependencyFiles(), unrelated) !=
      loaded.pipeline->dependencyFiles().end() &&
      std::ranges::find(loaded.pipeline->dependencyFiles(), missing) !=
      loaded.pipeline->dependencyFiles().end() &&
      std::ranges::find(loaded.pipeline->dependencyFiles(), selected) !=
      loaded.pipeline->dependencyFiles().end(),
      "a published pipeline must watch every consulted bank candidate")) co_return false;
  auto canceledSource = cardio::cancellation_source{};
  auto pending = pipetune::loadDspPipelineAsync(preset, {48000, 2, 128}, backend.backend,
      context, canceledSource.get_cancellation());
  canceledSource.cancel();
  auto canceled = false;
  try { static_cast<void>(co_await pending); }
  catch (const cardio::canceled_exception &) { canceled = true; }
  if (!check(canceled, "canceling an SFZ bank preparation must prevent publication")) co_return false;
  std::filesystem::remove(selected);
  std::filesystem::create_directory(selected);
  const auto failed = std::move(co_await pipetune::loadDspPipelineAsync(
      preset, {48000, 2, 128}, backend.backend, context, {}));
  auto audio = std::vector<float>(256);
  co_return check(!failed.pipeline && !failed.error.empty() &&
      std::ranges::find(failed.dependencyFiles, selected) != failed.dependencyFiles.end(),
      "a failed bank read must retain the failed candidate for recovery monitoring") &&
      check(loaded.pipeline->process(audio, 2, 128, 0) == pipetune::ProcessStatus::ok &&
            loaded.pipeline->activePluginCount() == 1,
            "a canceled or failed bank replacement must leave the published pipeline usable");
}

static cardio::promise<bool> testAsyncRoomPreparation(const std::filesystem::path &directory) {
  const auto measurements = directory / "measurements";
  std::filesystem::create_directories(measurements);
  const auto source = measurements / "room.json";
  const auto original = R"({"id":"room","averageFrequencyResponse":[[20,0],[1000,6],[20000,0]]})";
  std::ofstream(source) << original;
  const auto json = std::string(R"({"ms":"room","pm":"lin","tp":8192})");
  const auto document = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>(
      yyjson_read(json.data(), json.size(), 0), yyjson_doc_free);
  auto *parameters = yyjson_doc_get_root(document.get());
  const auto cache = pipetune::AssetCacheOptions{};
  auto cancel = cardio::cancellation_source{};
  auto first = pipetune::loadRoomAssetAsync(measurements, parameters, 48000, 2, cache, {}, pipetune::kDefaultAssetMemoryBytes);
  auto waiting = pipetune::loadRoomAssetAsync(measurements, parameters, 48000, 2, cache,
      cancel.get_cancellation(), pipetune::kDefaultAssetMemoryBytes);
  auto same = pipetune::loadRoomAssetAsync(measurements, parameters, 48000, 2, cache, {}, pipetune::kDefaultAssetMemoryBytes);
  cancel.cancel();
  auto canceled = false;
  try { static_cast<void>(co_await waiting); }
  catch (const cardio::canceled_exception &) { canceled = true; }
  const auto prepared = std::move(co_await first);
  const auto shared = std::move(co_await same);
  if (!check(canceled && prepared.error.empty() && prepared.prepared &&
      shared.prepared == prepared.prepared && shared.cacheHit,
      "Room EQ must share immutable filters without persistence when another queued reader is canceled")) co_return false;
  const auto faster = std::move(co_await pipetune::loadRoomAssetAsync(measurements, parameters, 96000, 2,
      cache, {}, pipetune::kDefaultAssetMemoryBytes));
  if (!check(faster.prepared && !faster.cacheHit && faster.prepared != prepared.prepared &&
      faster.prepared->asset.payload != prepared.prepared->asset.payload,
      "a Room EQ rate change must redesign its filter while retaining the older prepared result")) co_return false;
  const auto moved = directory / "moved-measurements";
  std::filesystem::create_directories(moved);
  std::ofstream(moved / "room.json") << original;
  const auto relocated = std::move(co_await pipetune::loadRoomAssetAsync(moved, parameters, 48000, 2,
      cache, {}, pipetune::kDefaultAssetMemoryBytes));
  if (!check(relocated.prepared && !relocated.cacheHit && relocated.prepared != prepared.prepared &&
      relocated.prepared->asset.payload == prepared.prepared->asset.payload,
      "identical measurements in different roots must retain separate source identities")) co_return false;
  co_await pipetune::verifyAssetSnapshots(prepared.snapshots, {});
  std::ofstream(source) << R"({"id":"room","averageFrequencyResponse":[[20,0],[1000,-6],[20000,0]]})";
  auto changed = false;
  try { co_await pipetune::verifyAssetSnapshots(prepared.snapshots, {}); }
  catch (const std::runtime_error &) { changed = true; }
  co_return check(changed, "a Room EQ measurement changed after design must prevent publication");
}

static bool testCombinedReservations() {
  auto previous = pipetune::AssetMemoryReservation(70, 100);
  if (!check(pipetune::availableAssetMemoryBytes(100) == 30,
      "phase admission must subtract all existing asset leases")) return false;
  auto rejected = false;
  try { const auto next = pipetune::AssetMemoryReservation(31, 100); }
  catch (const std::length_error &) { rejected = true; }
  if (!check(rejected, "old and new assets must consume the same process memory budget")) return false;
  auto retained = std::move(previous);
  retained.shrink(60);
  retained.resize(70, 100);
  rejected = false;
  try { retained.resize(101, 100); }
  catch (const std::length_error &) { rejected = true; }
  if (!check(rejected, "growing a phase reservation must preserve its old lease when the budget rejects it")) return false;
  retained.resize(60, 100);
  {
    const auto exact = pipetune::AssetMemoryReservation(40, 100);
    rejected = false;
    try { const auto overflow = pipetune::AssetMemoryReservation(1, 100); }
    catch (const std::length_error &) { rejected = true; }
    if (!check(rejected, "an exact-fit reservation must exclude any additional asset")) return false;
  }
  retained.shrink(0);
  const auto released = pipetune::AssetMemoryReservation(100, 100);
  rejected = false;
  try { const auto overflow = pipetune::AssetMemoryReservation(UINT64_MAX, UINT64_MAX); }
  catch (const std::length_error &) { rejected = true; }
  return check(rejected, "oversized reservations must reject before integer overflow or allocation");
}

static cardio::promise<void> testAsyncPreparation(cardio::dispatcher_group_glib &group,
    const std::filesystem::path &directory, bool &correct) {
  const auto backend = pipetune::loadDspBackend(pipetune::DspBackendKind::scalar);
  const auto context = pipetune::PipelineLoadContext{directory / "measurements", directory};
  const auto preset = directory / "empty.effetune_preset";
  auto generations = pipetune::PreparationGeneration{};
  const auto older = generations.begin();
  auto cancellation = older.source;
  auto pending = pipetune::loadDspPipelineAsync(preset, {48000, 2, 128}, backend.backend,
                                              context, cancellation.get_cancellation());
  correct = check(pending.try_result() == nullptr, "preparation must yield before completing native construction") && correct;
  const auto newer = generations.begin();
  correct = check(!generations.current(older) && generations.current(newer),
                  "new configuration intent did not invalidate the older candidate") && correct;
  auto canceled = false;
  try { static_cast<void>(co_await pending); }
  catch (const cardio::canceled_exception &) { canceled = true; }
  correct = check(canceled, "superseded preparation must be canceled before publication") && correct;
  auto preCanceled = false;
  try {
    static_cast<void>(co_await pipetune::loadDspPipelineAsync(directory / "never-open.effetune_preset",
        {48000, 2, 128}, backend.backend, context, cancellation.get_cancellation()));
  } catch (const cardio::canceled_exception &) { preCanceled = true; }
  correct = check(preCanceled, "an already canceled request must not attempt to open its preset") && correct;
  auto loaded = std::move(co_await pipetune::loadDspPipelineAsync(
      preset, {48000, 2, 128}, backend.backend, context, {}));
  correct = check(loaded.pipeline != nullptr && loaded.pipeline->activePluginCount() == 1 &&
      loaded.warnings.size() == 1, "asynchronous preparation lost the IR node or its diagnostics") && correct;
  if (loaded.pipeline) {
    auto rebuilding = pipetune::rebuildDspPipelineAsync(*loaded.pipeline, {96000, 2, 128}, {}, {});
    loaded.pipeline.reset();
    auto rebuilt = std::move(co_await rebuilding);
    correct = check(rebuilt.pipeline != nullptr && rebuilt.pipeline->sampleRate() == 96000 &&
        rebuilt.pipeline->activePluginCount() == 1,
        "a rebuild retained a dependency on the retired source engine") && correct;
  }
  generations.invalidate();
  correct = check(!generations.current(newer), "shutdown left a candidate publishable") && correct;
  generations.shutdown();
  const auto afterShutdown = generations.begin();
  correct = check(!generations.current(afterShutdown) && afterShutdown.source.get_cancellation().is_cancellation_requested(),
      "shutdown must reject new preparation as well as invalidate older candidates") && correct;

  const auto sharedPreset = directory / "shared.effetune_preset";
  auto input = std::ifstream(sharedPreset);
  const auto json = std::string(std::istreambuf_iterator<char>(input), {});
  const auto document = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>(
      yyjson_read(json.data(), json.size(), 0), yyjson_doc_free);
  auto *parameters = yyjson_obj_get(yyjson_arr_get(yyjson_obj_get(yyjson_doc_get_root(document.get()),
      "pipeline"), 0), "parameters");
  auto waitingCancellation = cardio::cancellation_source{};
  const auto cache = pipetune::AssetCacheOptions{};
  auto first = pipetune::loadIrAssetAsync(directory, parameters, 48000, 2, cache, {}, pipetune::kDefaultAssetMemoryBytes);
  auto waiting = pipetune::loadIrAssetAsync(directory, parameters, 48000, 2, cache,
      waitingCancellation.get_cancellation(), pipetune::kDefaultAssetMemoryBytes);
  auto same = pipetune::loadIrAssetAsync(directory, parameters, 48000, 2, cache, {}, pipetune::kDefaultAssetMemoryBytes);
  waitingCancellation.cancel();
  auto waitingCanceled = false;
  try { static_cast<void>(co_await waiting); }
  catch (const cardio::canceled_exception &) { waitingCanceled = true; }
  const auto prepared = std::move(co_await first);
  const auto reused = std::move(co_await same);
  correct = check(waitingCanceled && prepared.error.empty() && reused.error.empty() &&
      prepared.prepared != nullptr && prepared.prepared == reused.prepared && reused.cacheHit,
      "canceling one queued load must preserve a shared immutable result for the other requests") && correct;

  // A second dispatcher models the PipeWire main loop rebuilding while the
  // control service retains preparation results. No promise crosses groups.
  auto completion = cardio::promise_source<pipetune::IrAssetLoadResult>{};
  auto worker = std::thread([&] {
    auto other = pipetune::loadIrAsset(directory, parameters, 48000, 2, cache);
    completion.try_resolve(std::move(other));
  });
  const auto acrossDispatchers = std::move(co_await completion.get_promise());
  worker.join();
  correct = check(acrossDispatchers.prepared == prepared.prepared && acrossDispatchers.cacheHit,
      "prepared ownership must be reusable across dispatcher groups without copying its payload") && correct;
  co_await pipetune::verifyAssetSnapshots(prepared.snapshots, {});
  const auto source = prepared.snapshots.front().path;
  const auto original = std::move(co_await pipetune::readAssetFile(source, 64 * 1024 * 1024));
  std::ofstream(source, std::ios::binary) << "changed after preparation";
  auto changed = false;
  try { co_await pipetune::verifyAssetSnapshots(prepared.snapshots, {}); }
  catch (const std::runtime_error &) { changed = true; }
  correct = check(changed, "a completed asset must not publish after an earlier source snapshot changes") && correct;
  std::ofstream(source, std::ios::binary).write(reinterpret_cast<const char *>(original.data()), original.size());
  correct = co_await testAsyncSfzPreparation(directory) && correct;
  correct = co_await testAsyncSfzBankCandidates(directory) && correct;
  correct = co_await testSfzGeneratorWorkingBudget(directory) && correct;
  correct = co_await testAsyncRoomPreparation(directory) && correct;
  group.shutdown();
}

static cardio::promise<int> waitForPreparationCancellation(int ready, cardio::cancellation cancellation) {
  const auto descriptor = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (descriptor < 0) throw std::runtime_error("cannot create preparation barrier");
  if (write(ready, "R", 1) != 1) {
    close(descriptor);
    throw std::runtime_error("cannot announce the preparation barrier");
  }
  auto failure = std::exception_ptr{};
  try { co_await cardio::from_fd(descriptor, cardio::fd_event::read, cancellation); }
  catch (...) { failure = std::current_exception(); }
  close(descriptor);
  if (failure) std::rethrow_exception(failure);
  co_return 1;
}

static int runTerminationChild(int ready) {
  auto signals = sigset_t{};
  sigemptyset(&signals); sigaddset(&signals, SIGINT); sigaddset(&signals, SIGTERM);
  if (pthread_sigmask(SIG_BLOCK, &signals, nullptr) != 0) return 1;
  auto interrupted = false;
  auto canceled = false;
  try {
    static_cast<void>(pipetune::runPreparation<int>([&] {
      return pipetune::withPreparationTermination<int>([&](cardio::cancellation cancellation) {
        return waitForPreparationCancellation(ready, cancellation);
      }, {}, interrupted);
    }));
  } catch (const cardio::canceled_exception &) { canceled = true; }
  return interrupted && canceled ? 0 : 1;
}

static bool testPreparationTermination() {
  auto descriptors = std::array<int, 2>{};
  if (pipe(descriptors.data()) != 0) return false;
  const auto ready = std::to_string(descriptors[1]);
  const auto child = fork();
  if (child == 0) {
    close(descriptors[0]);
    execl("/proc/self/exe", "pipetune_asset_lifecycle_tests", "--termination-child", ready.c_str(), nullptr);
    _exit(127);
  }
  close(descriptors[1]);
  if (child < 0) { close(descriptors[0]); return false; }
  auto notification = char{};
  const auto entered = read(descriptors[0], &notification, 1) == 1 && notification == 'R';
  close(descriptors[0]);
  kill(child, entered ? SIGTERM : SIGKILL);
  auto status = 0;
  waitpid(child, &status, 0);
  return check(entered && WIFEXITED(status) && WEXITSTATUS(status) == 0,
      "termination must cancel and drain a suspended preparation without a running PipeWire loop");
}

// Run each mode in a fresh process so an external peak RSS measurement
// includes the original engine and the overlapping replacement storage.
static bool measureEdit(const std::filesystem::path &directory, bool incremental) {
  const auto path = writeSharedIrPreset(directory);
  auto id = std::string{};
  for (const auto &file : std::filesystem::directory_iterator(directory / "ir-library"))
    if (file.path().extension() == ".wav") id = file.path().stem().string();
  const auto write = [&](int latency) {
    std::ofstream(path) << R"([{"nm":"FDN Reverb","rt":2,"md":0},)"
        R"({"nm":"Headphone EQ","ga2":6,"tp":8192,"lt":0},)"
        R"({"nm":"5Band FIR PEQ","pm":"min","tp":8192,"f2":1000,"g2":6,"e2":true,"lt":"0"},)"
        R"({"nm":"IR Reverb","cr":"full","lt":)" << latency << R"(,"ir":")" << id << R"("}])";
  };
  const auto context = pipetune::PipelineLoadContext{directory / "measurements", directory};
  const auto options = pipetune::PipelineBuildOptions{48000, 2, 128};
  const auto backend = pipetune::loadDspBackend(pipetune::DspBackendKind::scalar);
  write(128);
  auto first = pipetune::loadDspPipeline(path, options, backend.backend, context);
  if (!check(first.pipeline && first.pipeline->activePluginCount() == 4, first.error.c_str())) return false;
  auto slot = pipetune::DspPipelineSlot(std::move(first.pipeline));
  auto pcm = std::array<float, 256>{};
  for (auto block = 0u; block < 128; ++block)
    if (slot.process(pcm, 2, 128, block / 375.0) != pipetune::ProcessStatus::ok) return false;
  write(256);
  const auto begin = std::chrono::steady_clock::now();
  if (incremental) {
    auto edit = pipetune::DspPipelineEdit(slot);
    if (!pipetune::runPreparation<bool>([&] { return edit.prepare({}, path, {}); }) ||
        !edit.commit(slot, {}, {})) return false;
  } else {
    auto second = pipetune::loadDspPipeline(path, options, backend.backend, context);
    if (!check(second.pipeline != nullptr, second.error.c_str())) return false;
    slot.replace(std::move(second.pipeline));
  }
  const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin);
  std::cout << (incremental ? "live" : "full") << " " << elapsed.count() << " ms\n";
  return check(slot.activeLatencyFrames() == 256, "measurement must activate the requested IR");
}

int main(int argc, char **argv) {
  if (argc == 3 && std::string_view(argv[1]) == "--termination-child") return runTerminationChild(std::stoi(argv[2]));
  const auto directory = std::filesystem::temp_directory_path() /
      ("pipetune-asset-lifecycle-" + std::to_string(getpid()));
  std::filesystem::create_directories(directory);
  if (argc == 2 && (std::string_view(argv[1]) == "--measure-live" || std::string_view(argv[1]) == "--measure-full")) {
    const auto success = measureEdit(directory, std::string_view(argv[1]) == "--measure-live");
    std::filesystem::remove_all(directory);
    return success ? 0 : 1;
  }
  if (!testPreparationTermination()) return 1;
  const auto diagnostics = testPreparationDiagnostics(directory);
  const auto dependencies = testFailedDependencies(directory);
  const auto publication = testPublishedDiagnostics();
  const auto sharing = testSharedPreparation(directory) && testIrEditPreservesTail(directory / "edit") &&
      testRoomTuningReload(directory / "room-reload") && testVirtualSpeakerChanges(directory) &&
      testLiveCompensation(directory / "latency") && testInterruptedEdits(directory / "interrupt");
  const auto sfzSharing = testSharedSfzPreparation(directory);
  const auto reservations = testCombinedReservations() && testFilterEdits(directory / "filters");
  auto asynchronous = true;
  auto *context = g_main_context_new();
  g_main_context_push_thread_default(context);
  {
    cardio::dispatcher_group_glib group(context);
    cardio::dispatcher_host_glib host(group);
    const auto operation = testAsyncPreparation(group, directory, asynchronous);
    host.park();
  }
  g_main_context_pop_thread_default(context);
  g_main_context_unref(context);
  std::filesystem::remove_all(directory);
  return diagnostics && dependencies && publication && sharing && sfzSharing && reservations && asynchronous ? 0 : 1;
}
