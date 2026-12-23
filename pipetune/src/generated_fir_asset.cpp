/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include "generated_fir_asset.h"

#include "dsp_backend_loader.h"
#include "bass_management_config.h"
#include "crosstalk_fir.h"
#include "asset_cache.h"
#include "remote_editor.h"
#include "speaker_virtualizer.h"
#include "room-eq/design.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <locale>
#include <sstream>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pipetune {

static constexpr auto kAssetHeaderBytes = std::uint32_t{32u};
static constexpr auto kAssetMagic = std::uint32_t{0x31415445u};
static constexpr auto kAssetCapacity = std::uint64_t{32u * 1024u * 1024u};
static constexpr auto kMonoTopology = std::uint32_t{1u};
static constexpr auto kMatrixTopology = std::uint32_t{4u};
static constexpr auto kMinimumMagnitude = 1.0e-8;
static constexpr auto kMagnitudeEpsilon = 1.0e-12;

struct GeneratedFirFftPlan {
  const DspBackendApi *api = nullptr;
  et_design_fft *handle = nullptr;
  std::uint32_t size = 0u;

  GeneratedFirFftPlan(const DspBackendApi &requestedApi,
                      std::uint32_t requestedSize)
      : api(&requestedApi), handle(requestedApi.designFftCreate(requestedSize)),
        size(requestedSize) {}

  ~GeneratedFirFftPlan() {
    if (handle != nullptr) {
      api->designFftDestroy(handle);
    }
  }

  GeneratedFirFftPlan(const GeneratedFirFftPlan &) = delete;
  GeneratedFirFftPlan &operator=(const GeneratedFirFftPlan &) = delete;
};

struct GeneratedFirSpectrum {
  std::vector<double> real;
  std::vector<double> imaginary;
};

struct GeneratedFirPath {
  std::uint32_t input;
  std::uint32_t output;
  std::uint32_t channel;
};

static std::string assetIndexedKey(char prefix, std::size_t index) {
  auto key = std::string(1u, prefix);
  key += std::to_string(index);
  return key;
}

static yyjson_val *assetObjectMember(yyjson_val *object,
                                     std::string_view key) {
  if (!yyjson_is_obj(object)) {
    return nullptr;
  }
  return yyjson_obj_getn(object, key.data(), key.size());
}

static double assetNumber(yyjson_val *parameters, std::string_view key,
                          double minimum, double maximum, double fallback) {
  auto *value = assetObjectMember(parameters, key);
  if (!yyjson_is_num(value)) {
    return fallback;
  }
  const auto number = yyjson_get_num(value);
  return std::isfinite(number) ? std::clamp(number, minimum, maximum)
                               : fallback;
}

static bool assetBoolean(yyjson_val *parameters, std::string_view key,
                         bool fallback) {
  auto *value = assetObjectMember(parameters, key);
  if (yyjson_is_bool(value)) {
    return yyjson_get_bool(value);
  }
  if (yyjson_is_num(value)) {
    return yyjson_get_num(value) != 0.0;
  }
  return fallback;
}

static std::string_view assetString(yyjson_val *parameters,
                                    std::string_view key,
                                    std::string_view fallback) {
  auto *value = assetObjectMember(parameters, key);
  return yyjson_is_str(value)
             ? std::string_view(yyjson_get_str(value), yyjson_get_len(value))
             : fallback;
}

static std::uint32_t assetHeadBlock(yyjson_val *parameters) {
  auto *value = assetObjectMember(parameters, "lt");
  auto candidate = std::int64_t{128};
  if (yyjson_is_str(value)) {
    const auto text =
        std::string_view(yyjson_get_str(value), yyjson_get_len(value));
    if (text == "0") {
      candidate = 0;
    } else if (text == "128") {
      candidate = 128;
    } else if (text == "256") {
      candidate = 256;
    } else if (text == "512") {
      candidate = 512;
    } else if (text == "1024") {
      candidate = 1024;
    }
  } else if (yyjson_is_int(value)) {
    candidate = yyjson_get_sint(value);
  }
  switch (candidate) {
  case 0:
  case 128:
  case 256:
  case 512:
  case 1024:
    return static_cast<std::uint32_t>(candidate);
  default:
    return 128u;
  }
}

static std::uint32_t assetTapCount(
    yyjson_val *parameters, std::span<const std::uint32_t> allowed,
    std::uint32_t fallback, bool acceptDecimalString = false) {
  auto *value = assetObjectMember(parameters, "tp");
  auto candidate = std::uint32_t{};
  if (yyjson_is_num(value)) {
    const auto number = yyjson_get_num(value);
    if (!std::isfinite(number) || std::trunc(number) != number || number < 0.0 ||
        number > std::numeric_limits<std::uint32_t>::max()) {
      return fallback;
    }
    candidate = static_cast<std::uint32_t>(number);
  } else if (acceptDecimalString && yyjson_is_str(value)) {
    const auto *begin = yyjson_get_str(value);
    const auto *end = begin + yyjson_get_len(value);
    const auto parsed = std::from_chars(begin, end, candidate);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return fallback;
  } else {
    return fallback;
  }
  return std::ranges::find(allowed, candidate) == allowed.end() ? fallback
                                                                : candidate;
}

static bool forwardGeneratedFirFft(GeneratedFirFftPlan &plan,
                                   std::span<const double> input,
                                   GeneratedFirSpectrum &spectrum,
                                   std::string &error) {
  if (plan.handle == nullptr || input.size() != plan.size) {
    error = "cannot prepare EffeTune's FIR design FFT";
    return false;
  }
  auto *fftInput = plan.api->designFftInput(plan.handle);
  if (fftInput == nullptr) {
    error = "EffeTune's FIR design FFT input is unavailable";
    return false;
  }
  for (auto index = std::size_t{0}; index < input.size(); ++index) {
    fftInput[index] = static_cast<float>(input[index]);
  }
  if (plan.api->designFftForward(plan.handle) != ET_OK) {
    error = "EffeTune's FIR design FFT forward transform failed";
    return false;
  }
  const auto *output = plan.api->designFftOutput(plan.handle);
  if (output == nullptr) {
    error = "EffeTune's FIR design FFT output is unavailable";
    return false;
  }
  const auto half = static_cast<std::size_t>(plan.size / 2u);
  spectrum.real.assign(half + 1u, 0.0);
  spectrum.imaginary.assign(half + 1u, 0.0);
  spectrum.real[0] = output[0];
  spectrum.real[half] = output[1];
  for (auto bin = std::size_t{1}; bin < half; ++bin) {
    spectrum.real[bin] = output[bin * 2u];
    spectrum.imaginary[bin] = output[bin * 2u + 1u];
  }
  return true;
}

static bool inverseGeneratedFirFft(GeneratedFirFftPlan &plan,
                                   std::span<const double> real,
                                   std::span<const double> imaginary,
                                   std::vector<double> &output,
                                   std::string &error) {
  const auto half = static_cast<std::size_t>(plan.size / 2u);
  if (plan.handle == nullptr || real.size() != half + 1u ||
      imaginary.size() != half + 1u) {
    error = "cannot prepare EffeTune's inverse FIR design FFT";
    return false;
  }
  auto *input = plan.api->designFftInput(plan.handle);
  if (input == nullptr) {
    error = "EffeTune's inverse FIR design FFT input is unavailable";
    return false;
  }
  std::fill_n(input, plan.size, 0.0F);
  input[0] = static_cast<float>(real[0]);
  input[1] = static_cast<float>(real[half]);
  for (auto bin = std::size_t{1}; bin < half; ++bin) {
    input[bin * 2u] = static_cast<float>(real[bin]);
    input[bin * 2u + 1u] = static_cast<float>(imaginary[bin]);
  }
  if (plan.api->designFftInverse(plan.handle) != ET_OK) {
    error = "EffeTune's FIR design FFT inverse transform failed";
    return false;
  }
  const auto *fftOutput = plan.api->designFftOutput(plan.handle);
  if (fftOutput == nullptr) {
    error = "EffeTune's inverse FIR design FFT output is unavailable";
    return false;
  }
  output.assign(fftOutput, fftOutput + plan.size);
  return true;
}

static std::uint64_t nextAssetPowerOfTwo(std::uint64_t value) {
  auto result = std::uint64_t{1u};
  while (result < value) {
    result *= 2u;
  }
  return result;
}

static std::uint64_t estimateGeneratedFirConvolverBytes(
    std::uint32_t frames, std::uint32_t assetChannels,
    std::uint32_t topology, std::uint32_t processingChannels,
    std::uint32_t headBlock, std::uint32_t pathCount,
    std::uint32_t inputCount) {
  // Keep this upper bound aligned with EffeTune's ir-plugin-contract.js so the
  // native kernel can reserve every partition before the real-time path starts.
  const auto paths = topology == kMonoTopology ? processingChannels : topology == 3u ? 4u : pathCount;
  const std::uint64_t inputs = topology == kMatrixTopology ? inputCount : processingChannels;
  const auto latency = headBlock;
  const auto head = headBlock == 0u ? std::uint32_t{128u} : headBlock;
  auto requiredRing = std::uint64_t{latency} + 4096u;
  auto convolverBytes = std::uint64_t{16u * 1024u};
  const auto addStage = [&](std::uint32_t block, std::uint32_t offset,
                            std::uint32_t end) {
    if (offset >= frames || end <= offset) {
      return;
    }
    const auto segmentFrames =
        static_cast<std::uint64_t>(std::min(end, frames) - offset);
    const auto required = static_cast<std::uint64_t>(latency) + offset +
                          block + 4096u;
    requiredRing = std::max(requiredRing, required);
    const auto fft = static_cast<std::uint64_t>(block) * 2u;
    const auto partitions = (segmentFrames + block - 1u) / block;
    const auto floatCount =
        3u * inputs * block + 2u * fft +
        (inputs + assetChannels) * partitions * fft +
        2u * fft * processingChannels;
    convolverBytes += 512u + floatCount * sizeof(float) +
                      nextAssetPowerOfTwo(paths) * 12u + 136u +
                      fft * sizeof(float);
  };
  addStage(head, latency == 0u ? 128u : 0u, 4u * head);
  for (auto block = 2u * head; block < 4096u; block *= 2u) {
    addStage(block, 2u * block, 4u * block);
  }
  addStage(4096u, 8192u, frames);
  convolverBytes += processingChannels * nextAssetPowerOfTwo(requiredRing) *
                    sizeof(float);
  if (latency == 0u) {
    convolverBytes +=
        (assetChannels + inputs) * 128u * sizeof(float);
  }
  convolverBytes += inputs * sizeof(float);
  return convolverBytes;
}

static std::uint64_t estimateGeneratedFirFootprint(
    std::uint32_t frames, std::uint32_t assetChannels,
    std::uint32_t topology, std::uint32_t processingChannels,
    std::uint32_t headBlock, std::uint32_t pathCount,
    std::uint32_t inputCount, std::uint64_t payloadBytes) {
  const auto convolverBytes = estimateGeneratedFirConvolverBytes(
      frames, assetChannels, topology, processingChannels, headBlock,
      pathCount, inputCount);
  const auto kernelBeginBound =
      payloadBytes + static_cast<std::uint64_t>(frames) * assetChannels * 16u +
      2u * 1024u * 1024u;
  return std::max(kernelBeginBound, payloadBytes + convolverBytes);
}

static void writeGeneratedFirUint32(std::span<std::uint8_t> bytes,
                                    std::size_t offset,
                                    std::uint32_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xffu);
  bytes[offset + 1u] = static_cast<std::uint8_t>((value >> 8u) & 0xffu);
  bytes[offset + 2u] = static_cast<std::uint8_t>((value >> 16u) & 0xffu);
  bytes[offset + 3u] = static_cast<std::uint8_t>((value >> 24u) & 0xffu);
}

static bool buildGeneratedFirPayload(
    PreparedDspAsset &result,
    std::span<const std::vector<float>> coefficientChannels,
    std::uint32_t sampleRate, std::uint32_t topology,
    std::span<const GeneratedFirPath> paths,
    std::uint32_t processingChannels, std::uint32_t inputCount,
    std::uint32_t headBlock) {
  if (coefficientChannels.empty() || coefficientChannels.front().empty()) {
    result.error = "generated FIR coefficients are empty";
    return false;
  }
  const auto frames = coefficientChannels.front().size();
  for (const auto &channel : coefficientChannels) {
    if (channel.size() != frames ||
        !std::ranges::all_of(channel,
                            [](float value) { return std::isfinite(value); })) {
      result.error = "generated FIR coefficients are invalid";
      return false;
    }
  }
  const auto payloadBytes =
      static_cast<std::uint64_t>(kAssetHeaderBytes) + paths.size() * 12u +
      static_cast<std::uint64_t>(coefficientChannels.size()) * frames *
          sizeof(float);
  const auto footprintBytes = estimateGeneratedFirFootprint(
      static_cast<std::uint32_t>(frames),
      static_cast<std::uint32_t>(coefficientChannels.size()), topology,
      processingChannels, headBlock, static_cast<std::uint32_t>(paths.size()),
      inputCount, payloadBytes);
  if (payloadBytes > kAssetCapacity || footprintBytes > kAssetCapacity ||
      payloadBytes > std::numeric_limits<std::uint32_t>::max() ||
      footprintBytes > std::numeric_limits<std::uint32_t>::max()) {
    result.error = "generated FIR asset exceeds EffeTune's 32 MiB limit";
    return false;
  }

  result.payload.assign(static_cast<std::size_t>(payloadBytes), 0u);
  auto payload = std::span<std::uint8_t>(result.payload);
  writeGeneratedFirUint32(payload, 0u, kAssetMagic);
  writeGeneratedFirUint32(
      payload, 4u, static_cast<std::uint32_t>(coefficientChannels.size()));
  writeGeneratedFirUint32(payload, 8u, static_cast<std::uint32_t>(frames));
  writeGeneratedFirUint32(payload, 12u, sampleRate);
  writeGeneratedFirUint32(payload, 16u, topology);
  writeGeneratedFirUint32(payload, 20u,
                          static_cast<std::uint32_t>(paths.size()));
  auto offset = std::size_t{kAssetHeaderBytes};
  for (const auto &path : paths) {
    writeGeneratedFirUint32(payload, offset, path.input);
    writeGeneratedFirUint32(payload, offset + 4u, path.output);
    writeGeneratedFirUint32(payload, offset + 8u, path.channel);
    offset += 12u;
  }
  for (const auto &channel : coefficientChannels) {
    for (const auto sample : channel) {
      writeGeneratedFirUint32(payload, offset, std::bit_cast<std::uint32_t>(sample));
      offset += sizeof(float);
    }
  }
  result.info = {
      .channels = static_cast<std::uint32_t>(coefficientChannels.size()),
      .frames = static_cast<std::uint32_t>(frames),
      .topology = topology,
      .head_block = headBlock,
      .rate_divider = 1u,
      .path_count = static_cast<std::uint32_t>(paths.size()),
      .input_count = inputCount,
      .processing_channels = processingChannels,
      .footprint_bytes = static_cast<std::uint32_t>(footprintBytes),
      .byte_size = static_cast<std::uint32_t>(payloadBytes),
  };
  return true;
}

static bool generatedFirMinimumPhase(
    GeneratedFirFftPlan &plan, std::span<const double> magnitudes,
    std::vector<double> &phase, std::string &error) {
  // The real cepstrum construction is the same minimum-phase transform used by
  // EffeTune's FIR Crossover and 5Band FIR PEQ designers.
  auto logMagnitude = std::vector<double>(magnitudes.size());
  for (auto bin = std::size_t{0}; bin < magnitudes.size(); ++bin) {
    logMagnitude[bin] = std::log(std::max(kMinimumMagnitude, magnitudes[bin]));
  }
  auto zeroImaginary = std::vector<double>(magnitudes.size(), 0.0);
  auto cepstrum = std::vector<double>();
  if (!inverseGeneratedFirFft(plan, logMagnitude, zeroImaginary, cepstrum,
                              error)) {
    return false;
  }
  for (auto index = std::size_t{1}; index < plan.size / 2u; ++index) {
    cepstrum[index] *= 2.0;
  }
  std::fill(cepstrum.begin() + plan.size / 2u + 1u, cepstrum.end(), 0.0);
  auto spectrum = GeneratedFirSpectrum{};
  if (!forwardGeneratedFirFft(plan, cepstrum, spectrum, error)) {
    return false;
  }
  phase = std::move(spectrum.imaginary);
  return true;
}

static std::vector<double> generatedFirWindow(std::uint32_t taps,
                                              bool minimumPhase) {
  auto window = std::vector<double>(taps, 1.0);
  if (minimumPhase) {
    const auto fadeStart = static_cast<std::uint32_t>(
        std::floor(static_cast<double>(taps) * 0.9));
    for (auto index = fadeStart; index < taps; ++index) {
      const auto denominator = std::max<std::uint32_t>(
          1u, taps - fadeStart - 1u);
      const auto fraction = static_cast<double>(index - fadeStart) /
                            static_cast<double>(denominator);
      window[index] = 0.5 +
                      0.5 * std::cos(std::numbers::pi * fraction);
    }
    return window;
  }
  const auto edge = static_cast<double>(taps) * 0.05;
  for (auto index = std::uint32_t{0}; index < taps; ++index) {
    if (static_cast<double>(index) < edge) {
      window[index] = 0.5 -
                      0.5 * std::cos(std::numbers::pi * index / edge);
    } else if (static_cast<double>(index) > taps - edge) {
      window[index] =
          0.5 - 0.5 * std::cos(std::numbers::pi * (taps - index) / edge);
    }
  }
  return window;
}

static double generatedFirCrossoverLowWeight(double frequency, double cutoff,
                                             double slope) {
  if (!(frequency > 0.0)) {
    return 1.0;
  }
  const auto octaveDecibels = 20.0 * std::log10(2.0);
  const auto exponent =
      slope / octaveDecibels * std::log(frequency / cutoff);
  if (exponent <= -36.0) {
    return 1.0;
  }
  if (exponent >= 36.0) {
    return 0.0;
  }
  return 1.0 / (1.0 + std::exp(exponent));
}

static bool designGeneratedFirImpulse(
    GeneratedFirFftPlan &plan, std::span<const double> magnitudes,
    std::span<const double> window, bool minimumPhase,
    std::vector<float> &channel, std::string &error) {
  const auto fftSize = plan.size;
  const auto taps = static_cast<std::uint32_t>(window.size());
  auto real = std::vector<double>(fftSize / 2u + 1u, 0.0);
  auto imaginary = std::vector<double>(fftSize / 2u + 1u, 0.0);
  if (minimumPhase) {
    auto filterPhase = std::vector<double>();
    if (!generatedFirMinimumPhase(plan, magnitudes, filterPhase,
                                  error)) {
      return false;
    }
    for (auto bin = std::uint32_t{0}; bin <= fftSize / 2u; ++bin) {
      real[bin] = magnitudes[bin] * std::cos(filterPhase[bin]);
      imaginary[bin] =
          magnitudes[bin] * std::sin(filterPhase[bin]);
    }
  } else {
    for (auto bin = std::uint32_t{0}; bin <= fftSize / 2u; ++bin) {
      switch (bin & 3u) {
      case 0u:
        real[bin] = magnitudes[bin];
        break;
      case 1u:
        imaginary[bin] = -magnitudes[bin];
        break;
      case 2u:
        real[bin] = -magnitudes[bin];
        break;
      default:
        imaginary[bin] = magnitudes[bin];
        break;
      }
    }
  }
  imaginary.front() = 0.0;
  imaginary.back() = 0.0;
  auto time = std::vector<double>();
  if (!inverseGeneratedFirFft(plan, real, imaginary, time, error)) {
    return false;
  }
  channel.resize(taps);
  for (auto index = std::uint32_t{0}; index < taps; ++index) {
    channel[index] = static_cast<float>(time[index] * window[index]);
  }
  return true;
}

static PreparedDspAsset designFirCrossover(
    yyjson_val *parameters, float requestedSampleRate,
    std::uint32_t processingChannels, const DspBackendApi &api) {
  auto result = PreparedDspAsset{};
  // EffeTune 2.9 passes stereo through without a convolution asset.
  if (processingChannels == 2u) {
    return result;
  }
  if (processingChannels < 4u || processingChannels > 16u ||
      processingChannels % 2u != 0u) {
    result.omissionReason =
        "requires two channels or an even channel selection from 4 through 16";
    return result;
  }
  static constexpr std::array allowedTaps = {
      512u, 1024u, 2048u, 4096u, 8192u, 16384u, 32768u, 65536u, 131072u};
  static constexpr std::array allowedSlopes = {
      24u, 48u, 72u, 96u, 144u, 192u, 288u, 384u};
  const auto sampleRate = static_cast<std::uint32_t>(std::clamp(
      std::round(static_cast<double>(requestedSampleRate)), 8000.0, 768000.0));
  const auto taps = assetTapCount(parameters, allowedTaps, 32768u, true);
  const auto phase = assetString(parameters, "pm", "min");
  const auto minimumPhase = phase != "lin";
  const auto requestedBands = static_cast<std::uint32_t>(std::clamp(
      std::round(assetNumber(parameters, "bc", 2.0, 4.0, 2.0)), 2.0, 4.0));
  const auto bandCount = std::min(requestedBands, processingChannels / 2u);
  const auto maximumFrequency = static_cast<double>(sampleRate) * 0.48;
  auto frequencies = std::array<double, 3>{2000.0, 4000.0, 8000.0};
  auto slopes = std::array<double, 3>{24.0, 24.0, 24.0};
  for (auto index = std::size_t{0}; index < frequencies.size(); ++index) {
    const auto key = assetIndexedKey('f', index + 1u);
    frequencies[index] =
        assetNumber(parameters, key, 10.0, maximumFrequency,
                    std::clamp(frequencies[index], 10.0, maximumFrequency));
    const auto slopeKey = assetIndexedKey('s', index + 1u);
    const auto requestedSlope = static_cast<std::uint32_t>(std::abs(std::round(
        assetNumber(parameters, slopeKey, -384.0, 384.0, -24.0))));
    slopes[index] = std::ranges::find(allowedSlopes, requestedSlope) ==
                            allowedSlopes.end()
                        ? 24.0
                        : requestedSlope;
  }
  for (auto index = std::uint32_t{0}; index < bandCount - 1u; ++index) {
    const auto minimum = index == 0u ? 10.0 : frequencies[index - 1u] + 1.0;
    const auto maximum =
        maximumFrequency - static_cast<double>(bandCount - index - 2u);
    frequencies[index] = std::clamp(frequencies[index], minimum, maximum);
  }

  const auto fftSize = taps * 2u;
  auto plan = GeneratedFirFftPlan(api, fftSize);
  if (plan.handle == nullptr) {
    result.error = "cannot allocate EffeTune's FIR crossover design FFT";
    return result;
  }
  auto magnitudes = std::vector<std::vector<double>>(
      bandCount, std::vector<double>(fftSize / 2u + 1u, 0.0));
  for (auto bin = std::uint32_t{0}; bin <= fftSize / 2u; ++bin) {
    const auto frequency = static_cast<double>(bin) * sampleRate / fftSize;
    auto remainder = 1.0;
    for (auto crossover = std::uint32_t{0}; crossover < bandCount - 1u;
         ++crossover) {
      const auto low = generatedFirCrossoverLowWeight(
          frequency, frequencies[crossover], slopes[crossover]);
      magnitudes[crossover][bin] = remainder * low;
      remainder *= 1.0 - low;
    }
    magnitudes[bandCount - 1u][bin] = remainder;
  }

  const auto window = generatedFirWindow(taps, minimumPhase);
  auto channels = std::vector<std::vector<float>>();
  channels.reserve(bandCount);
  for (auto band = std::uint32_t{0}; band < bandCount; ++band) {
    auto channel = std::vector<float>();
    if (!designGeneratedFirImpulse(plan, magnitudes[band], window, minimumPhase,
                                   channel, result.error)) return result;
    channels.push_back(std::move(channel));
  }
  if (!minimumPhase) {
    auto &last = channels.back();
    const auto reconstructionDelay = taps / 2u;
    for (auto index = std::uint32_t{0}; index < taps; ++index) {
      auto value = index == reconstructionDelay ? 1.0F : 0.0F;
      for (auto band = std::uint32_t{0}; band < bandCount - 1u; ++band) {
        value -= channels[band][index];
      }
      last[index] = value;
    }
  }

  auto paths = std::vector<GeneratedFirPath>();
  paths.reserve(bandCount * 2u);
  for (auto band = std::uint32_t{0}; band < bandCount; ++band) {
    paths.push_back({.input = 0u, .output = band * 2u, .channel = band});
    paths.push_back(
        {.input = 1u, .output = band * 2u + 1u, .channel = band});
  }
  result.bandCount = bandCount;
  result.filterDelaySamples = minimumPhase ? 0u : taps / 2u;
  static_cast<void>(buildGeneratedFirPayload(
      result, channels, sampleRate, kMatrixTopology, paths,
      processingChannels, 2u, assetHeadBlock(parameters)));
  return result;
}

PreparedDspAsset designBassManagementAsset(
    const BassManagementConfig &config, float requestedSampleRate,
    std::uint32_t maxFrames, const DspBackendApi &api) {
  auto result = PreparedDspAsset{};
  if (!config.error.empty()) {
    result.error = config.error;
    return result;
  }
  if (!config.linear || config.lowpassInputs.empty()) return result;
  const auto count = static_cast<std::uint32_t>(config.lowpassInputs.size());
  const auto width = config.processingChannels;
  const auto payloadBytes = kAssetHeaderBytes + count * (12ull + config.taps * 4ull);
  const auto convolverBytes = estimateGeneratedFirConvolverBytes(
      config.taps, count, kMatrixTopology, width, 128u, count, width);
  // Bass Management also reserves three audio buffers, a fixed delay line,
  // and four banks of 16 IIR filters. 512 bytes bounds each native filter.
  const auto workingBytes = (3ull * maxFrames + 16513ull) * width * sizeof(float) +
                            4ull * 16ull * 512ull;
  if (payloadBytes + convolverBytes + workingBytes > kAssetCapacity) {
    result.error = "Bass Management FIR, convolution and working buffers exceed EffeTune's 32 MiB limit";
    return result;
  }
  const auto sampleRate = static_cast<std::uint32_t>(std::clamp(
      std::round(static_cast<double>(requestedSampleRate)), 8000.0, 768000.0));
  auto plan = GeneratedFirFftPlan(api, config.taps * 2u);
  if (plan.handle == nullptr) {
    result.error = "cannot allocate Bass Management design FFT";
    return result;
  }
  const auto window = generatedFirWindow(config.taps, false);
  auto channels = std::vector<std::vector<float>>();
  auto paths = std::vector<GeneratedFirPath>();
  for (const auto input : config.lowpassInputs) {
    const auto index = static_cast<std::uint32_t>(channels.size());
    paths.push_back({input, input, index});
    auto identical = index;
    for (auto previous = 0u; previous < index; ++previous) {
      const auto other = config.lowpassInputs[previous];
      if (config.frequencies[input] == config.frequencies[other] &&
          config.slopes[input] == config.slopes[other]) {
        identical = previous;
        break;
      }
    }
    if (identical != index) {
      channels.push_back(channels[identical]);
      continue;
    }
    auto magnitudes = std::vector<double>(config.taps + 1u);
    for (auto bin = 0u; bin <= config.taps; ++bin) {
      magnitudes[bin] = generatedFirCrossoverLowWeight(
          static_cast<double>(bin) * sampleRate / plan.size,
          config.frequencies[input], config.slopes[input]);
    }
    auto channel = std::vector<float>();
    if (!designGeneratedFirImpulse(plan, magnitudes, window, false, channel,
                                   result.error)) return result;
    channels.push_back(std::move(channel));
  }
  result.filterDelaySamples = config.taps / 2u;
  static_cast<void>(buildGeneratedFirPayload(result, channels, sampleRate,
      kMatrixTopology, paths, width, width, 128u));
  if (!result.error.empty()) result.error = "Bass Management: " + result.error;
  return result;
}

struct FiveBandFirCoefficients {
  double b0;
  double b1;
  double b2;
  double a1;
  double a2;
};

struct FiveBandFirBand {
  std::string_view type;
  double frequency;
  double gain;
  double q;
  double slope;
  bool enabled;
};

static FiveBandFirCoefficients fiveBandFirCoefficients(
    const FiveBandFirBand &band, double sampleRate) {
  const auto center = std::min(band.frequency, sampleRate * 0.49);
  const auto omega = 2.0 * std::numbers::pi * center / sampleRate;
  const auto cosine = std::cos(omega);
  const auto sine = std::sin(omega);
  const auto amplitude = std::pow(10.0, band.gain / 40.0);
  const auto alpha = sine / (2.0 * band.q);
  const auto root = std::sqrt(amplitude);
  auto b0 = 0.0;
  auto b1 = 0.0;
  auto b2 = 0.0;
  auto a0 = 0.0;
  auto a1 = 0.0;
  auto a2 = 0.0;
  if (band.type == "lp") {
    b0 = (1.0 - cosine) / 2.0;
    b1 = 1.0 - cosine;
    b2 = b0;
    a0 = 1.0 + alpha;
    a1 = -2.0 * cosine;
    a2 = 1.0 - alpha;
  } else if (band.type == "hp") {
    b0 = (1.0 + cosine) / 2.0;
    b1 = -(1.0 + cosine);
    b2 = b0;
    a0 = 1.0 + alpha;
    a1 = -2.0 * cosine;
    a2 = 1.0 - alpha;
  } else if (band.type == "ls") {
    b0 = amplitude * ((amplitude + 1.0) - (amplitude - 1.0) * cosine +
                      2.0 * root * alpha);
    b1 = 2.0 * amplitude *
         ((amplitude - 1.0) - (amplitude + 1.0) * cosine);
    b2 = amplitude * ((amplitude + 1.0) - (amplitude - 1.0) * cosine -
                      2.0 * root * alpha);
    a0 = (amplitude + 1.0) + (amplitude - 1.0) * cosine +
         2.0 * root * alpha;
    a1 = -2.0 * ((amplitude - 1.0) + (amplitude + 1.0) * cosine);
    a2 = (amplitude + 1.0) + (amplitude - 1.0) * cosine -
         2.0 * root * alpha;
  } else if (band.type == "hs") {
    b0 = amplitude * ((amplitude + 1.0) + (amplitude - 1.0) * cosine +
                      2.0 * root * alpha);
    b1 = -2.0 * amplitude *
         ((amplitude - 1.0) + (amplitude + 1.0) * cosine);
    b2 = amplitude * ((amplitude + 1.0) + (amplitude - 1.0) * cosine -
                      2.0 * root * alpha);
    a0 = (amplitude + 1.0) - (amplitude - 1.0) * cosine +
         2.0 * root * alpha;
    a1 = 2.0 * ((amplitude - 1.0) - (amplitude + 1.0) * cosine);
    a2 = (amplitude + 1.0) - (amplitude - 1.0) * cosine -
         2.0 * root * alpha;
  } else if (band.type == "bp") {
    b0 = alpha;
    b1 = 0.0;
    b2 = -alpha;
    a0 = 1.0 + alpha;
    a1 = -2.0 * cosine;
    a2 = 1.0 - alpha;
  } else if (band.type == "no") {
    b0 = 1.0;
    b1 = -2.0 * cosine;
    b2 = 1.0;
    a0 = 1.0 + alpha;
    a1 = -2.0 * cosine;
    a2 = 1.0 - alpha;
  } else {
    b0 = 1.0 + alpha * amplitude;
    b1 = -2.0 * cosine;
    b2 = 1.0 - alpha * amplitude;
    a0 = 1.0 + alpha / amplitude;
    a1 = -2.0 * cosine;
    a2 = 1.0 - alpha / amplitude;
  }
  const auto inverseA0 = 1.0 / a0;
  return {b0 * inverseA0, b1 * inverseA0, b2 * inverseA0,
          a1 * inverseA0, a2 * inverseA0};
}

static double fiveBandFirMagnitude(const FiveBandFirCoefficients &coefficients,
                                   double frequency, double sampleRate) {
  const auto omega = 2.0 * std::numbers::pi * frequency / sampleRate;
  const auto numeratorReal = coefficients.b0 +
                             coefficients.b1 * std::cos(omega) +
                             coefficients.b2 * std::cos(2.0 * omega);
  const auto numeratorImaginary =
      -coefficients.b1 * std::sin(omega) -
      coefficients.b2 * std::sin(2.0 * omega);
  const auto denominatorReal = 1.0 + coefficients.a1 * std::cos(omega) +
                               coefficients.a2 * std::cos(2.0 * omega);
  const auto denominatorImaginary =
      -coefficients.a1 * std::sin(omega) -
      coefficients.a2 * std::sin(2.0 * omega);
  return std::max(std::hypot(numeratorReal, numeratorImaginary),
                  kMinimumMagnitude) /
         std::max(std::hypot(denominatorReal, denominatorImaginary),
                  kMinimumMagnitude);
}

static PreparedDspAsset designFiveBandFirPeq(
    yyjson_val *parameters, float requestedSampleRate,
    std::uint32_t processingChannels, const DspBackendApi &api) {
  auto result = PreparedDspAsset{};
  static constexpr std::array allowedTaps = {
      8192u, 16384u, 32768u, 65536u, 131072u};
  static constexpr std::array allowedTypes = {
      std::string_view{"pk"}, std::string_view{"lp"},
      std::string_view{"hp"}, std::string_view{"ls"},
      std::string_view{"hs"}, std::string_view{"bp"},
      std::string_view{"no"}};
  static constexpr std::array defaultFrequencies = {
      100.0, 316.0, 1000.0, 3160.0, 10000.0};
  const auto sampleRate = static_cast<std::uint32_t>(std::clamp(
      std::round(static_cast<double>(requestedSampleRate)), 8000.0, 768000.0));
  const auto taps = assetTapCount(parameters, allowedTaps, 32768u);
  const auto minimumPhase = assetString(parameters, "pm", "min") != "lin";
  const auto maximumFrequency =
      std::min(static_cast<double>(sampleRate) * 0.49, 20000.0);
  auto bands = std::array<FiveBandFirBand, 5>{};
  for (auto index = std::size_t{0}; index < bands.size(); ++index) {
    const auto suffix = std::to_string(index);
    const auto requestedType = assetString(parameters, "t" + suffix, "pk");
    const auto type = std::ranges::find(allowedTypes, requestedType) ==
                              allowedTypes.end()
                          ? std::string_view{"pk"}
                          : requestedType;
    bands[index] = {
        .type = type,
        .frequency = assetNumber(
            parameters, "f" + suffix, 20.0, maximumFrequency,
            std::min(defaultFrequencies[index], maximumFrequency)),
        .gain = assetNumber(parameters, "g" + suffix, -20.0, 20.0, 0.0),
        .q = assetNumber(parameters, "q" + suffix, 0.1, 100.0, 0.7),
        .slope =
            assetNumber(parameters, "s" + suffix, 0.1, 384.0, 12.0),
        .enabled = assetBoolean(parameters, "e" + suffix, true),
    };
  }

  const auto fftSize = taps * 2u;
  auto plan = GeneratedFirFftPlan(api, fftSize);
  if (plan.handle == nullptr) {
    result.error = "cannot allocate EffeTune's 5Band FIR PEQ design FFT";
    return result;
  }
  struct ActiveBand {
    FiveBandFirCoefficients coefficients;
    double exponent;
  };
  auto activeBands = std::vector<ActiveBand>();
  for (const auto &band : bands) {
    const auto alwaysActive = band.type == "lp" || band.type == "hp" ||
                              band.type == "bp" || band.type == "no";
    if (band.enabled && (alwaysActive || band.gain != 0.0)) {
      activeBands.push_back(
          {.coefficients = fiveBandFirCoefficients(band, sampleRate),
           .exponent = band.type == "lp" || band.type == "hp"
                           ? band.slope / 12.0
                           : 1.0});
    }
  }
  auto magnitudes = std::vector<double>(fftSize / 2u + 1u, 1.0);
  for (auto bin = std::uint32_t{0}; bin <= fftSize / 2u; ++bin) {
    const auto frequency = static_cast<double>(bin) * sampleRate / fftSize;
    auto magnitude = 1.0;
    for (const auto &band : activeBands) {
      const auto bandMagnitude =
          fiveBandFirMagnitude(band.coefficients, frequency, sampleRate);
      magnitude *= band.exponent != 1.0 && bandMagnitude < 1.0
                       ? std::pow(bandMagnitude, band.exponent)
                       : bandMagnitude;
    }
    magnitudes[bin] = std::max(magnitude, kMinimumMagnitude);
  }
  auto real = std::vector<double>(magnitudes.size(), 0.0);
  auto imaginary = std::vector<double>(magnitudes.size(), 0.0);
  if (minimumPhase) {
    auto phase = std::vector<double>();
    if (!generatedFirMinimumPhase(plan, magnitudes, phase, result.error)) {
      return result;
    }
    for (auto bin = std::size_t{0}; bin < magnitudes.size(); ++bin) {
      real[bin] = magnitudes[bin] * std::cos(phase[bin]);
      imaginary[bin] = magnitudes[bin] * std::sin(phase[bin]);
    }
  } else {
    for (auto bin = std::size_t{0}; bin < magnitudes.size(); ++bin) {
      switch (bin & 3u) {
      case 0u:
        real[bin] = magnitudes[bin];
        break;
      case 1u:
        imaginary[bin] = -magnitudes[bin];
        break;
      case 2u:
        real[bin] = -magnitudes[bin];
        break;
      default:
        imaginary[bin] = magnitudes[bin];
        break;
      }
    }
  }
  imaginary.front() = 0.0;
  imaginary.back() = 0.0;
  auto time = std::vector<double>();
  if (!inverseGeneratedFirFft(plan, real, imaginary, time, result.error)) {
    return result;
  }
  const auto window = generatedFirWindow(taps, minimumPhase);
  auto channels = std::vector<std::vector<float>>(1u,
                                                   std::vector<float>(taps));
  for (auto index = std::uint32_t{0}; index < taps; ++index) {
    channels[0][index] = static_cast<float>(time[index] * window[index]);
  }
  result.filterDelaySamples = minimumPhase ? 0u : taps / 2u;
  static_cast<void>(buildGeneratedFirPayload(
      result, channels, sampleRate, kMonoTopology,
      std::span<const GeneratedFirPath>{}, processingChannels, 0u,
      assetHeadBlock(parameters)));
  return result;
}

struct GroupDelayEqCurve {
  std::array<double, 15> positions{};
  std::array<double, 15> values{};
  std::array<double, 15> slopes{};
  double fadeStart = 0.0;
  double fadeEnd = 0.0;

  double evaluate(double frequency) const {
    static constexpr std::array frequencies = {
        25.0,   40.0,   63.0,   100.0,  160.0,
        250.0,  400.0,  630.0,  1000.0, 1600.0,
        2500.0, 4000.0, 6300.0, 10000.0, 16000.0};
    if (frequency >= fadeEnd) {
      return 0.0;
    }
    auto value = 0.0;
    if (frequency <= frequencies.front()) {
      value = values.front();
    } else if (frequency >= frequencies.back()) {
      value = values.back();
    } else {
      const auto position = std::log10(frequency);
      auto segment = std::size_t{0};
      while (segment < positions.size() - 2u &&
             position > positions[segment + 1u]) {
        ++segment;
      }
      const auto width = positions[segment + 1u] - positions[segment];
      const auto ratio = (position - positions[segment]) / width;
      const auto squared = ratio * ratio;
      const auto cubed = squared * ratio;
      value = (2.0 * cubed - 3.0 * squared + 1.0) * values[segment] +
              (cubed - 2.0 * squared + ratio) * width * slopes[segment] +
              (-2.0 * cubed + 3.0 * squared) * values[segment + 1u] +
              (cubed - squared) * width * slopes[segment + 1u];
    }
    if (frequency > fadeStart) {
      value *= 0.5 +
               0.5 * std::cos(std::numbers::pi *
                              (frequency - fadeStart) /
                              (fadeEnd - fadeStart));
    }
    return value;
  }
};

static GroupDelayEqCurve groupDelayEqCurve(
    const std::array<double, 15> &delays, double sampleRate) {
  static constexpr std::array frequencies = {
      25.0,   40.0,   63.0,   100.0,  160.0,
      250.0,  400.0,  630.0,  1000.0, 1600.0,
      2500.0, 4000.0, 6300.0, 10000.0, 16000.0};
  auto curve = GroupDelayEqCurve{};
  for (auto index = std::size_t{0}; index < frequencies.size(); ++index) {
    curve.positions[index] = std::log10(frequencies[index]);
    curve.values[index] = delays[index];
  }
  auto secants = std::array<double, 14>{};
  for (auto index = std::size_t{0}; index < secants.size(); ++index) {
    secants[index] =
        (curve.values[index + 1u] - curve.values[index]) /
        (curve.positions[index + 1u] - curve.positions[index]);
  }
  curve.slopes.front() = secants.front();
  curve.slopes.back() = secants.back();
  for (auto index = std::size_t{1}; index < curve.slopes.size() - 1u;
       ++index) {
    const auto previous = secants[index - 1u];
    const auto next = secants[index];
    if (previous * next <= 0.0) {
      continue;
    }
    const auto leftWidth =
        curve.positions[index] - curve.positions[index - 1u];
    const auto rightWidth =
        curve.positions[index + 1u] - curve.positions[index];
    const auto leftWeight = 2.0 * rightWidth + leftWidth;
    const auto rightWeight = rightWidth + 2.0 * leftWidth;
    curve.slopes[index] =
        (leftWeight + rightWeight) /
        (leftWeight / previous + rightWeight / next);
  }
  curve.fadeEnd = std::min(20000.0, sampleRate * 0.45);
  curve.fadeStart = std::min(frequencies.back(), curve.fadeEnd * 0.9);
  return curve;
}

struct GroupDelayPeqBand {
  std::string_view type;
  double frequency;
  double delay;
  double q;
  double logFrequency;
  double bellScale = 0.0;
  double shelfSlope = 0.0;
  double angularFrequency = 0.0;
  double filterNormalization = 0.0;
};

static double groupDelayPeqSecondOrder(double frequency,
                                       const GroupDelayPeqBand &band) {
  const auto omega = 2.0 * std::numbers::pi * frequency;
  const auto omegaSquared = omega * omega;
  const auto centerSquared =
      band.angularFrequency * band.angularFrequency;
  const auto difference = centerSquared - omegaSquared;
  const auto damping = band.angularFrequency * omega / band.q;
  return (band.angularFrequency / band.q) *
         (omegaSquared + centerSquared) /
         (difference * difference + damping * damping);
}

static double groupDelayPeqShape(double frequency,
                                 const GroupDelayPeqBand &band) {
  if (band.type == "pk") {
    const auto position =
        band.bellScale * (std::log2(frequency) - band.logFrequency);
    return band.delay *
           std::exp(-std::numbers::ln2 * position * position);
  }
  if (band.type == "ls") {
    const auto position = std::log2(frequency) - band.logFrequency;
    return band.delay / (1.0 + std::exp(band.shelfSlope * position));
  }
  if (band.type == "hs") {
    const auto position = band.logFrequency - std::log2(frequency);
    return band.delay / (1.0 + std::exp(band.shelfSlope * position));
  }
  return band.delay * groupDelayPeqSecondOrder(frequency, band) *
         band.filterNormalization;
}

struct GroupDelayPeqCurve {
  std::vector<GroupDelayPeqBand> bands;
  double limit = 0.0;
  double fadeStart = 0.0;
  double fadeEnd = 0.0;

  double evaluate(double frequency) const {
    if (frequency >= fadeEnd) {
      return 0.0;
    }
    const auto held = std::max(frequency, 20.0);
    auto value = 0.0;
    for (const auto &band : bands) {
      value += groupDelayPeqShape(held, band);
    }
    value = std::clamp(value, -limit, limit);
    if (frequency > fadeStart) {
      value *= 0.5 +
               0.5 * std::cos(std::numbers::pi *
                              (frequency - fadeStart) /
                              (fadeEnd - fadeStart));
    }
    return value;
  }
};

template <typename Curve>
static bool designGroupDelayImpulse(const Curve &curve, std::uint32_t taps,
                                    std::uint32_t sampleRate,
                                    const DspBackendApi &api,
                                    std::vector<float> &coefficients,
                                    std::string &error) {
  const auto fftSize = taps * 2u;
  auto plan = GeneratedFirFftPlan(api, fftSize);
  if (plan.handle == nullptr) {
    error = "cannot allocate EffeTune's group delay design FFT";
    return false;
  }
  const auto bins = static_cast<std::size_t>(fftSize / 2u + 1u);
  auto real = std::vector<double>(bins, 0.0);
  auto imaginary = std::vector<double>(bins, 0.0);
  const auto step = 2.0 * std::numbers::pi / fftSize;
  const auto samplesPerMillisecond = sampleRate / 1000.0;
  auto deviationPhase = 0.0;
  auto previous = curve.evaluate(0.0) * samplesPerMillisecond;
  real.front() = 1.0;
  for (auto bin = std::size_t{1}; bin < bins; ++bin) {
    const auto frequency =
        static_cast<double>(bin) * sampleRate / fftSize;
    const auto deviation =
        curve.evaluate(frequency) * samplesPerMillisecond;
    deviationPhase += 0.5 * (previous + deviation) * step;
    previous = deviation;
    const auto phase =
        -(step * static_cast<double>(bin) * (taps / 2u) + deviationPhase);
    real[bin] = std::cos(phase);
    imaginary[bin] = std::sin(phase);
  }
  real.back() = real.back() < 0.0 ? -1.0 : 1.0;
  imaginary.back() = 0.0;

  auto impulse = std::vector<double>();
  if (!inverseGeneratedFirFft(plan, real, imaginary, impulse, error)) {
    return false;
  }
  // Alternate the finite-length and unit-magnitude constraints exactly as the
  // EffeTune Group Delay designers do. This turns the ideal all-pass spectrum
  // into a bounded FIR without introducing a separate runtime dependency.
  for (auto pass = std::uint32_t{0}; pass < 12u; ++pass) {
    std::fill(impulse.begin() + taps, impulse.end(), 0.0);
    auto spectrum = GeneratedFirSpectrum{};
    if (!forwardGeneratedFirFft(plan, impulse, spectrum, error)) {
      return false;
    }
    auto converged = true;
    for (auto bin = std::size_t{0}; bin < spectrum.real.size(); ++bin) {
      const auto magnitude =
          std::hypot(spectrum.real[bin], spectrum.imaginary[bin]);
      if (magnitude < kMagnitudeEpsilon) {
        continue;
      }
      if (magnitude > 1.0001 || magnitude < 0.9999) {
        converged = false;
      }
      spectrum.real[bin] /= magnitude;
      spectrum.imaginary[bin] /= magnitude;
    }
    if (converged) {
      break;
    }
    if (!inverseGeneratedFirFft(plan, spectrum.real, spectrum.imaginary,
                                impulse, error)) {
      return false;
    }
  }
  coefficients.resize(taps);
  for (auto index = std::uint32_t{0}; index < taps; ++index) {
    coefficients[index] = static_cast<float>(impulse[index]);
  }
  return true;
}

static PreparedDspAsset designGroupDelayEq(
    yyjson_val *parameters, float requestedSampleRate,
    std::uint32_t processingChannels, const DspBackendApi &api) {
  auto result = PreparedDspAsset{};
  static constexpr std::array allowedTaps = {4096u, 8192u, 16384u, 32768u};
  const auto sampleRate = static_cast<std::uint32_t>(std::clamp(
      std::round(static_cast<double>(requestedSampleRate)), 8000.0, 768000.0));
  const auto taps = assetTapCount(parameters, allowedTaps, 16384u);
  result.info.head_block = assetHeadBlock(parameters);
  const auto limit =
      (taps / 2.0 - taps / 16.0) * 1000.0 / sampleRate;
  auto delays = std::array<double, 15>{};
  auto hasDelay = false;
  for (auto index = std::size_t{0}; index < delays.size(); ++index) {
    delays[index] = assetNumber(parameters, assetIndexedKey('d', index),
                                -limit, limit, 0.0);
    hasDelay = hasDelay || delays[index] != 0.0;
  }
  result.filterDelaySamples = taps / 2u;
  if (!hasDelay) {
    return result;
  }
  const auto curve = groupDelayEqCurve(delays, sampleRate);
  auto channels = std::vector<std::vector<float>>(1u);
  if (!designGroupDelayImpulse(curve, taps, sampleRate, api, channels.front(),
                               result.error)) {
    return result;
  }
  static_cast<void>(buildGeneratedFirPayload(
      result, channels, sampleRate, kMonoTopology,
      std::span<const GeneratedFirPath>{}, processingChannels, 0u,
      assetHeadBlock(parameters)));
  return result;
}

static PreparedDspAsset designGroupDelayPeq(
    yyjson_val *parameters, float requestedSampleRate,
    std::uint32_t processingChannels, const DspBackendApi &api) {
  auto result = PreparedDspAsset{};
  static constexpr std::array allowedTaps = {4096u, 8192u, 16384u, 32768u};
  static constexpr std::array allowedTypes = {
      std::string_view{"pk"}, std::string_view{"ls"},
      std::string_view{"hs"}, std::string_view{"fl"}};
  static constexpr std::array defaultFrequencies = {
      100.0, 316.0, 1000.0, 3160.0, 10000.0};
  const auto sampleRate = static_cast<std::uint32_t>(std::clamp(
      std::round(static_cast<double>(requestedSampleRate)), 8000.0, 768000.0));
  const auto taps = assetTapCount(parameters, allowedTaps, 16384u);
  result.info.head_block = assetHeadBlock(parameters);
  const auto rawLimit =
      (taps / 2.0 - taps / 16.0) * 1000.0 / sampleRate;
  const auto limit = std::floor(rawLimit * 10.0) / 10.0;
  auto curve = GroupDelayPeqCurve{
      .bands = {},
      .limit = limit,
      .fadeStart = std::min(20000.0, sampleRate * 0.45) * 0.9,
      .fadeEnd = std::min(20000.0, sampleRate * 0.45),
  };
  curve.bands.reserve(defaultFrequencies.size());
  for (auto index = std::size_t{0}; index < defaultFrequencies.size();
       ++index) {
    const auto suffix = std::to_string(index);
    if (!assetBoolean(parameters, "e" + suffix, true)) {
      continue;
    }
    const auto requestedType = assetString(parameters, "t" + suffix, "pk");
    const auto type = std::ranges::find(allowedTypes, requestedType) ==
                              allowedTypes.end()
                          ? std::string_view{"pk"}
                          : requestedType;
    const auto frequency = assetNumber(parameters, "f" + suffix, 20.0,
                                       20000.0,
                                       defaultFrequencies[index]);
    const auto delay =
        assetNumber(parameters, "d" + suffix, -limit, limit, 0.0);
    if (delay == 0.0) {
      continue;
    }
    const auto q =
        assetNumber(parameters, "q" + suffix, 0.1, 100.0, 0.7);
    auto band = GroupDelayPeqBand{
        .type = type,
        .frequency = frequency,
        .delay = delay,
        .q = q,
        .logFrequency = std::log2(frequency),
    };
    if (type == "pk") {
      const auto bandwidth =
          (2.0 / std::numbers::ln2) * std::asinh(1.0 / (2.0 * q));
      band.bellScale = 2.0 / bandwidth;
    } else if (type == "ls" || type == "hs") {
      band.shelfSlope = q * std::log(4.0);
    } else {
      band.angularFrequency = 2.0 * std::numbers::pi * frequency;
      auto extremumFrequency = 0.0;
      if (q > 1.0 / std::sqrt(3.0)) {
        const auto extremum = std::sqrt(4.0 - 1.0 / (q * q)) - 1.0;
        extremumFrequency = frequency * std::sqrt(extremum);
      }
      extremumFrequency =
          std::min(extremumFrequency, sampleRate / 2.0);
      band.filterNormalization =
          1.0 / groupDelayPeqSecondOrder(extremumFrequency, band);
    }
    curve.bands.push_back(band);
  }

  result.filterDelaySamples = taps / 2u;
  if (curve.bands.empty()) {
    return result;
  }
  auto channels = std::vector<std::vector<float>>(1u);
  if (!designGroupDelayImpulse(curve, taps, sampleRate, api, channels.front(),
                               result.error)) {
    return result;
  }
  static_cast<void>(buildGeneratedFirPayload(
      result, channels, sampleRate, kMonoTopology,
      std::span<const GeneratedFirPath>{}, processingChannels, 0u,
      assetHeadBlock(parameters)));
  return result;
}

static unsigned speakerAngle(yyjson_val *parameters) {
  const auto value = assetNumber(parameters, "sa", 0, 180, 0);
  const auto text = assetString(parameters, "sa", "");
  for (const auto angle : {20u, 30u, 40u, 50u, 60u})
    if (value == angle || text == std::to_string(angle)) return angle;
  return 30;
}

cardio::promise<IrAssetLoadResult> loadVirtualSpeakersAsync(yyjson_val *parameters, std::uint32_t sampleRate,
    const AssetCacheOptions &cache, cardio::cancellation cancellation, std::uint64_t maximumMemoryBytes) {
  auto result = IrAssetLoadResult{};
  try {
    const auto config = VirtualSpeakerSettings{sampleRate, assetString(parameters, "hd", "ku100"),
        speakerAngle(parameters), assetNumber(parameters, "hs", 80, 120, 100),
        assetNumber(parameters, "tc", 0, 100, 50), assetNumber(parameters, "rm", 0, 100, 0),
        assetNumber(parameters, "rd", 100, 500, 250),
        static_cast<unsigned>(std::round(160.0 * sampleRate / 48000))};
    const auto headBlock = assetHeadBlock(parameters);
    auto &pool = assetPreparationPool();
    const auto lock = std::move(co_await pool.mutex.lock(cancellation));
    auto memory = AssetMemoryReservation(64ull * 1024 * 1024, maximumMemoryBytes);
    const auto file = remoteEditorDirectory() / "js/speaker-virtualizer/hrir-data.generated.js";
    const auto data = std::move(co_await readAssetFile(file, 1024 * 1024, cancellation));
    // Strength and output gain are applied by the DSP after convolution.
    auto identity = std::ostringstream{};
    identity.imbue(std::locale::classic());
    identity << "speaker-virtualizer/491e9007/ETA1/" << assetSha256(data) << '/' << sampleRate << '/' << headBlock
             << '/' << config.angle << std::hexfloat << '/' << config.size << '/' << config.tone
             << '/' << config.room << '/' << config.decay << '/' << config.head;
    const auto text = identity.str();
    const auto key = assetSha256({reinterpret_cast<const std::uint8_t *>(text.data()), text.size()});
    auto owned = std::make_shared<SharedPreparedAsset>();
    auto cached = std::move(co_await readAssetCache(cache, key, kAssetCapacity, cancellation));
    if (cached) {
      result.cacheHit = true;
      owned->asset = std::move(cached->asset);
      owned->cachePin = std::move(cached->pin);
    } else {
      const auto channels = std::move(co_await designVirtualSpeakers(config, data, cancellation));
      owned->asset.filterDelaySamples = config.delay;
      if (!buildGeneratedFirPayload(owned->asset, channels, sampleRate, 3u, {}, 2u, 0u, headBlock))
        throw std::runtime_error(owned->asset.error);
      auto saved = std::move(co_await writeAssetCache(cache, key, owned->asset, owned->diagnostics, cancellation));
      owned->cachePin = std::move(saved.pin);
      if (!saved.error.empty()) owned->diagnostics.push_back("Could not cache virtual speakers: " + saved.error);
    }
    memory.shrink(owned->asset.payload.capacity());
    owned->memory = std::move(memory);
    result.prepared = std::move(owned);
  } catch (const cardio::canceled_exception &) { throw; }
  catch (const std::exception &error) {
    result.error = std::string("Speaker Virtualizer: ") + error.what();
  }
  co_return result;
}

PreparedDspAsset designCrosstalkAsset(const CrosstalkMeasurements &measurements,
                                      yyjson_val *parameters, float sampleRate,
                                      std::uint32_t processingChannels) {
  auto result = PreparedDspAsset{};
  if (processingChannels != 2u) {
    result.omissionReason = "Crosstalk Cancellation requires a stereo channel selection";
    return result;
  }
  const auto designed = designCrosstalkFir(measurements, parameters, sampleRate);
  if (!designed.error.empty()) {
    result.omissionReason = designed.error;
    return result;
  }
  result.filterDelaySamples = static_cast<std::uint32_t>(designed.channels.front().size() / 2u);
  static_cast<void>(buildGeneratedFirPayload(result, designed.channels,
      static_cast<std::uint32_t>(sampleRate), 3u, {}, 2u, 0u, assetHeadBlock(parameters)));
  if (!result.error.empty()) { result.omissionReason = std::move(result.error); result.error.clear(); }
  return result;
}

static PreparedDspAsset designHeadphoneEq(yyjson_val *parameters, float sampleRate,
                                         std::uint32_t processingChannels) {
  auto result = PreparedDspAsset{};
  constexpr std::array rates{44100.0F, 48000.0F, 88200.0F, 96000.0F, 176400.0F, 192000.0F};
  if (std::ranges::find(rates, sampleRate) == rates.end()) {
    result.omissionReason = "Headphone EQ does not support this sample rate";
    return result;
  }
  auto config = assets::RoomEqConfiguration{};
  config.sampleRate = static_cast<std::uint32_t>(sampleRate);
  constexpr std::array taps{8192u, 16384u, 32768u, 65536u, 131072u};
  config.taps = assetTapCount(parameters, taps, 32768u);
  config.phase = assetString(parameters, "pm", "min") == "lin" ?
      assets::RoomEqPhase::Linear : assets::RoomEqPhase::Minimum;
  config.highFrequency = assetNumber(parameters, "uf", 1000, 20000, 10000);
  config.maxBoostDb = assetNumber(parameters, "mb", 0, 18, 6);
  config.correctionAmount = assetNumber(parameters, "ca", -100, 100, 100) / 100;
  config.smoothing = assetNumber(parameters, "sm", 0.02, 1, 0.17);
  config.limitPeakGain = assetBoolean(parameters, "ah", true);
  constexpr std::array centers{100, 316, 1000, 3160, 10000};
  for (auto index = std::size_t{0}; index < centers.size(); ++index) {
    const auto suffix = "a" + std::to_string(index);
    const auto shape = assetString(parameters, "t" + suffix, "pk");
    const auto type = shape == "ls" ? assets::RoomEqBandType::LowShelf :
                      shape == "hs" ? assets::RoomEqBandType::HighShelf : assets::RoomEqBandType::Peak;
    config.eqBands.push_back({type, assetBoolean(parameters, "e" + suffix, true),
        assetNumber(parameters, "f" + suffix, 20, 20000, centers[index]),
        assetNumber(parameters, "g" + suffix, -20, 20, 0),
        assetNumber(parameters, "q" + suffix, 0.1, type == assets::RoomEqBandType::Peak ? 10 : 2, 1)});
  }

  // EffeTune saves one level per 1/24-octave grid point, including both endpoints.
  auto source = assets::RoomEqSource{};
  auto *measured = assetObjectMember(parameters, "mr");
  auto *target = assetObjectMember(parameters, "mt");
  constexpr auto steps = 240u; // ceil(24 * log2(20000 / 20))
  if (yyjson_arr_size(measured) == steps + 1 && yyjson_arr_size(target) == steps + 1) {
    yyjson_arr_iter measuredIt = yyjson_arr_iter_with(measured);
    yyjson_arr_iter targetIt = yyjson_arr_iter_with(target);
    for (auto i = 0u; i <= steps; ++i) {
      auto *m = yyjson_arr_iter_next(&measuredIt);
      auto *t = yyjson_arr_iter_next(&targetIt);
      if (!yyjson_is_num(m) || !yyjson_is_num(t)) break;
      source.response.push_back({20 * std::pow(1000.0, static_cast<double>(i) / steps),
                                 yyjson_get_num(m) - yyjson_get_num(t)});
    }
    source.assigned = source.response.size() == steps + 1;
  }
  const auto design = assets::designRoomEq(config, std::span(&source, 1));
  result.filterDelaySamples = design.filterDelaySamples;
  buildGeneratedFirPayload(result, design.channels, config.sampleRate, kMonoTopology, {},
                           processingChannels, 0, assetHeadBlock(parameters));
  return result;
}

bool supportsGeneratedFirAsset(std::string_view displayName) noexcept {
  return displayName == "FIR Crossover" || displayName == "5Band FIR PEQ" ||
         displayName == "Group Delay EQ" ||
         displayName == "Group Delay PEQ" || displayName == "Headphone EQ";
}

PreparedDspAsset designGeneratedFirAsset(
    std::string_view displayName, yyjson_val *parameters, float sampleRate,
    std::uint32_t processingChannels, const DspBackendApi &api) {
  if (displayName == "Headphone EQ") {
    return designHeadphoneEq(parameters, sampleRate, processingChannels);
  }
  if (displayName == "FIR Crossover") {
    return designFirCrossover(parameters, sampleRate, processingChannels, api);
  }
  if (displayName == "5Band FIR PEQ") {
    return designFiveBandFirPeq(parameters, sampleRate, processingChannels,
                                api);
  }
  if (displayName == "Group Delay EQ") {
    return designGroupDelayEq(parameters, sampleRate, processingChannels, api);
  }
  if (displayName == "Group Delay PEQ") {
    return designGroupDelayPeq(parameters, sampleRate, processingChannels,
                               api);
  }
  auto result = PreparedDspAsset{};
  result.error = "the DSP does not support generated FIR assets";
  return result;
}

} // namespace pipetune
