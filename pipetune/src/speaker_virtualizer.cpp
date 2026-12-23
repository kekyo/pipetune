/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
/* Adapted from EffeTune v2.23.0 js/speaker-virtualizer/design-core.js.
 * Copyright (c) 2025-2026 Yoshiyuki Kobayashi. MIT; see packaging/copyright.
 */
#include "speaker_virtualizer.h"
#include "common/resample.h"
#include "measurement_store.h"
#include "preparation_dispatcher.h"
#include "room-eq/numeric.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <memory>
#include <numbers>
#include <numeric>
#include <stdexcept>

namespace pipetune {

using assets::room_eq::Spectrum;
using assets::room_eq::realTransform;
using assets::room_eq::inverseRealTransform;
using Response = std::vector<double>;
using SpeakerPaths = std::array<Response, 4>;
using SpeakerSpectra = std::array<Spectrum, 4>;
using HeadResponses = std::map<unsigned, SpeakerPaths>;

static constexpr double kRate = 48000;
static constexpr auto kDirectSize = 4096u;
static constexpr auto kDirectFrames = 896u;
static constexpr auto kTailStart = 1200u;
static constexpr auto pi = std::numbers::pi;

static HeadResponses decodeHead(std::span<const std::uint8_t> data, std::string_view id) {
  // Extract only the JSON literal. Never evaluate the installed editor script.
  const auto module = std::string_view(reinterpret_cast<const char *>(data.data()), data.size());
  const auto start = module.find('{'), end = module.rfind('}');
  if (end == std::string_view::npos || start >= end) throw std::invalid_argument("missing head response data");
  const auto doc = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>(
      yyjson_read(module.data() + start, end - start + 1, 0), yyjson_doc_free);
  auto *root = yyjson_doc_get_root(doc.get());
  auto *angles = yyjson_obj_get(root, "angles");
  if (yyjson_get_uint(yyjson_obj_get(root, "sampleRate")) != 48000 ||
      yyjson_get_uint(yyjson_obj_get(root, "taps")) != 256 || yyjson_arr_size(angles) != 5)
    throw std::invalid_argument("unexpected head response format");
  auto *heads = yyjson_obj_get(root, "heads");
  for (std::size_t i = 0; i < yyjson_arr_size(heads); ++i) {
    auto *head = yyjson_arr_get(heads, i);
    if (!yyjson_equals_strn(yyjson_obj_get(head, "id"), id.data(), id.size())) continue;
    const auto scale = yyjson_get_num(yyjson_obj_get(head, "scale"));
    auto *samples = yyjson_obj_get(head, "samples");
    auto bytes = std::vector<std::uint8_t>{};
    if (!(scale > 0 && scale < 1) || !yyjson_is_str(samples) ||
        !decodeMeasurementBytes({yyjson_get_str(samples), yyjson_get_len(samples)}, bytes) ||
        bytes.size() != 5 * 4 * 256 * 2)
      throw std::invalid_argument("invalid head response samples");
    auto result = HeadResponses{};
    std::size_t offset = 0;
    for (unsigned angle = 20; angle <= 60; angle += 10) {
      if (yyjson_get_uint(yyjson_arr_get(angles, angle / 10 - 2)) != angle)
        throw std::invalid_argument("unexpected head response angle");
      for (auto &path : result[angle]) {
        path.resize(256);
        for (auto &sample : path) {
          const auto word = static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
          sample = std::bit_cast<std::int16_t>(word) * scale;
          offset += 2;
        }
      }
    }
    return result;
  }
  throw std::invalid_argument("selected head response is unavailable");
}

static double energy(const Response &signal) {
  return std::inner_product(signal.begin(), signal.end(), signal.begin(), 0.0);
}

// A quiet precursor can cross an amplitude threshold well before the wavefront.
template<typename T>
static double onset(const std::vector<T> &path) {
  double total = 0;
  for (const double sample : path) total += sample * sample;
  if (!(total > 0)) throw std::invalid_argument("empty head response");
  const auto threshold = total * 0.15;
  double sum = 0;
  for (std::size_t i = 0; i < path.size(); ++i) {
    const double sample = path[i];
    const auto power = sample * sample;
    if (sum + power >= threshold) return i - 0.5 + (threshold - sum) / power;
    sum += power;
  }
  return path.size() - 1;
}

static Spectrum spectrum(const Response &magnitude, const Response &phase, double delay = 0) {
  const auto half = magnitude.size() - 1;
  auto result = Spectrum{Response(half + 1), Response(half + 1)};
  for (std::size_t bin = 0; bin <= half; ++bin) {
    const auto angle = phase[bin] - pi * bin * delay / half;
    result.real[bin] = magnitude[bin] * std::cos(angle);
    result.imag[bin] = magnitude[bin] * std::sin(angle);
  }
  result.imag.front() = result.imag.back() = 0;
  return result;
}

static Spectrum transform(Response path, std::size_t size) {
  path.resize(size);
  return realTransform(path);
}

static double square(double value) { return value * value; }

static double centerPower(const SpeakerSpectra &paths, std::size_t bin) {
  double sum = 0;
  for (unsigned ear = 0; ear < 2; ++ear)
    sum += square(paths[ear].real[bin] + paths[ear + 2].real[bin]) +
           square(paths[ear].imag[bin] + paths[ear + 2].imag[bin]);
  return sum * 0.5;
}

static Spectrum toneCorrection(const SpeakerSpectra &paths, double amount) {
  constexpr double hz = kRate / kDirectSize;
  auto frequencies = Response(kDirectSize / 2);
  auto power = Response(frequencies.size());
  double reference = 0;
  unsigned count = 0;
  for (std::size_t i = 0; i < power.size(); ++i) {
    frequencies[i] = hz * (i + 1);
    power[i] = centerPower(paths, i + 1);
    if (frequencies[i] >= 500 && frequencies[i] <= 2000) {
      reference += power[i];
      ++count;
    }
  }
  reference /= count;
  const auto sigma = 1 / (6 * std::sqrt(2 * std::log(2.0)));
  const auto smoothed = assets::room_eq::smooth(frequencies, power, sigma);
  auto magnitude = Response(power.size() + 1);
  for (std::size_t i = 0; i < smoothed.size(); ++i) {
    const auto gain = std::sqrt(reference / std::max(1e-12, smoothed[i]));
    magnitude[i + 1] = std::pow(std::min(std::pow(10.0, 0.6), gain), amount / 100);
  }
  magnitude[0] = magnitude[1];
  return spectrum(magnitude, assets::room_eq::minimumPhase(magnitude, 1e-10));
}

static SpeakerSpectra directSpectra(const SpeakerPaths &head, double headSize) {
  auto spectra = SpeakerSpectra{};
  for (unsigned i = 0; i < 4; ++i) {
    const auto raw = transform(head[i], kDirectSize);
    auto magnitude = Response(raw.real.size());
    for (std::size_t bin = 0; bin < magnitude.size(); ++bin)
      magnitude[bin] = std::hypot(raw.real[bin], raw.imag[bin]);
    const auto phase = assets::room_eq::minimumPhase(magnitude, 1e-10);
    // Reconstruct the minimum-phase waveform and restore only the measured
    // arrival difference between ears, scaled for the selected head size.
    const auto direct = inverseRealTransform(spectrum(magnitude, phase));
    const auto relative = (onset(head[i]) - onset(head[i < 2 ? 0 : 3])) * headSize / 100;
    spectra[i] = spectrum(magnitude, phase, 160 + relative - onset(direct));
  }
  return spectra;
}

static SpeakerPaths renderDirect(SpeakerSpectra spectra, const Spectrum &eq) {
  if (!eq.real.empty()) {
    for (auto &path : spectra) {
      for (std::size_t bin = 0; bin < path.real.size(); ++bin) {
        const auto real = path.real[bin] * eq.real[bin] - path.imag[bin] * eq.imag[bin];
        path.imag[bin] = path.real[bin] * eq.imag[bin] + path.imag[bin] * eq.real[bin];
        path.real[bin] = real;
      }
    }
  }
  auto result = SpeakerPaths{};
  for (unsigned i = 0; i < 4; ++i) {
    auto &path = result[i];
    path = inverseRealTransform(spectra[i]);
    path.resize(kDirectFrames);
    for (unsigned n = 0; n < 64; ++n) path[n] *= 0.5 - 0.5 * std::cos(pi * n / 64);
    for (unsigned n = 0; n < 128; ++n) path[kDirectFrames - n - 1] *= 0.5 - 0.5 * std::cos(pi * n / 128);
  }
  return result;
}

static Response roomColor(const HeadResponses &head) {
  auto power = Response(257);
  for (const auto &entry : head) {
    for (const auto &path : entry.second) {
      const auto raw = transform(path, 512);
      for (std::size_t i = 0; i < power.size(); ++i)
        power[i] += square(raw.real[i]) + square(raw.imag[i]);
    }
  }
  for (auto &value : power) value = std::sqrt(value / (4 * head.size()));
  auto color = inverseRealTransform(spectrum(power, assets::room_eq::minimumPhase(power, 1e-10)));
  color.resize(64);
  for (unsigned i = 48; i < 64; ++i) color[i] *= 0.5 + 0.5 * std::cos(pi * (i - 48) / 15);
  const auto norm = std::sqrt(energy(color));
  if (!(norm > 0)) throw std::invalid_argument("invalid diffuse field");
  for (auto &value : color) value /= norm;
  return color;
}

static void addTail(SpeakerPaths &paths, const SpeakerPaths &direct, const HeadResponses &head,
                    double amount, unsigned frames, cardio::cancellation cancellation) {
  const auto color = roomColor(head);
  auto envelope = Response(frames);
  for (unsigned i = 0; i < frames; ++i) {
    const auto fade = std::min(1.0, i / 288.0) * std::min(1.0, (frames - 1 - i) / 128.0);
    envelope[i] = fade * std::pow(10.0, -3.0 * i / frames);
  }
  double total = 0;
  for (const auto &path : direct) total += energy(path);
  const auto gain = 0.5 * amount / 100 * std::sqrt(total / 4 / energy(envelope));
  constexpr std::array seeds{0x40c7f2a1u, 0xa83799e3u, 0x280b912bu, 0x63d84f21u};
  for (unsigned i = 0; i < 4; ++i) {
    cancellation.throw_if_cancellation_requested();
    auto seed = seeds[i];
    auto white = Response(frames + color.size() - 1);
    for (auto &sample : white) {
      seed ^= seed << 13;
      seed ^= seed >> 17;
      seed ^= seed << 5;
      sample = (seed / 2147483648.0 - 1) * std::sqrt(3.0);
    }
    for (unsigned n = 0; n < frames; ++n) {
      double sample = 0;
      for (std::size_t tap = 0; tap < color.size(); ++tap)
        sample += white[n + color.size() - 1 - tap] * color[tap];
      paths[i][kTailStart + n] += sample * gain * envelope[n];
    }
  }
}

static void addReflections(SpeakerPaths &paths, const HeadResponses &head, const VirtualSpeakerSettings &settings,
                           const Spectrum &eq, std::map<unsigned, SpeakerPaths> &rendered,
                           cardio::cancellation cancellation) {
  // Mirror a speaker 1.5 m away in the floor, ceiling, side walls and rear wall.
  struct Image { double x, y, z, gain; };
  for (unsigned input = 0; input < 2; ++input) {
    const auto angle = settings.angle * pi / 180 * (input == 0 ? 1 : -1);
    const auto x = 1.5 * std::sin(angle), y = 1.5 * std::cos(angle);
    for (const auto image : {Image{x, y, -2.4, 0.28}, Image{x, y, 3, 0.22},
                             Image{4.7 - x, y, 0, 0.33}, Image{-4.7 - x, y, 0, 0.33},
                             Image{x, -3.8 - y, 0, 0.27}}) {
      const auto length = std::hypot(image.x, image.y, image.z);
      const auto delay = static_cast<unsigned>(std::round((length - 1.5) * kRate / 343));
      const auto gain = image.gain * 1.5 / length * settings.room / 100;
      const auto bearing = std::abs(std::atan2(image.x, image.y) * 180 / pi);
      const auto nearest = std::ranges::min_element(head, {}, [bearing](const auto &entry) {
        return std::abs(entry.first - bearing);
      });
      auto [it, inserted] = rendered.try_emplace(nearest->first);
      if (inserted) {
        cancellation.throw_if_cancellation_requested();
        it->second = renderDirect(directSpectra(nearest->second, settings.size), eq);
      }
      for (unsigned ear = 0; ear < 2; ++ear) {
        const auto &response = it->second[(image.x >= 0 ? 0 : 2) + ear];
        for (std::size_t n = 0; n < response.size(); ++n)
          paths[2 * input + ear][delay + n] += response[n] * gain;
      }
    }
  }
}

// Use equal parts common and independent pink noise, weighted by octave.
static double stereoPower(const SpeakerPaths &paths) {
  const auto size = std::bit_ceil(std::max<std::size_t>(kDirectSize, paths.front().size()));
  auto spectra = SpeakerSpectra{};
  for (unsigned i = 0; i < 4; ++i) spectra[i] = transform(paths[i], size);
  const auto hz = kRate / size;
  double total = 0, weights = 0;
  for (auto i = static_cast<unsigned>(std::ceil(40 / hz)); i <= std::floor(16000 / hz); ++i) {
    double independent = 0;
    for (const auto &path : spectra) independent += square(path.real[i]) + square(path.imag[i]);
    total += (centerPower(spectra, i) + independent / 2) / (2 * i);
    weights += 1.0 / i;
  }
  if (!(total / weights > 1e-12)) throw std::invalid_argument("no usable virtual speaker level");
  return total / weights;
}

cardio::promise<std::array<std::vector<float>, 4>> designVirtualSpeakers(
    const VirtualSpeakerSettings &settings, std::span<const std::uint8_t> data, cardio::cancellation cancellation) {
  const auto head = decodeHead(data, settings.head);
  auto rendered = std::map<unsigned, SpeakerPaths>{};
  auto spectra = directSpectra(head.at(settings.angle), settings.size);
  // Reflections keep the tone correction of the physical speaker pair.
  const auto eq = settings.tone > 0 ? toneCorrection(spectra, settings.tone) : Spectrum{};
  const auto &direct = rendered.emplace(settings.angle, renderDirect(std::move(spectra), eq)).first->second;
  auto paths = direct;
  const auto tail = settings.room > 0 ? static_cast<unsigned>(std::round(settings.decay * 48)) : 0u;
  const auto frames = (tail ? kTailStart + tail : kDirectFrames) + 96;
  const auto taps = std::bit_ceil(static_cast<unsigned>(std::round(frames * (settings.rate / kRate))));
  if (taps > 131072) throw std::invalid_argument("virtual speaker response too long");
  for (auto &path : paths) path.resize(frames);
  if (tail) {
    co_await preparationCheckpoint(cancellation);
    addReflections(paths, head, settings, eq, rendered, cancellation);
    co_await preparationCheckpoint(cancellation);
    addTail(paths, direct, head, settings.room, tail, cancellation);
  }
  co_await preparationCheckpoint(cancellation);
  const auto gain = kRate / settings.rate / std::sqrt(stereoPower(paths));
  auto channels = std::array<std::vector<float>, 4>{};
  for (unsigned input = 0; input < 2; ++input) {
    // Align both ears by the direct response on the speaker's own side.
    const auto &reference = (tail ? direct : paths)[3 * input];
    const auto aligned = assets::resampleMeasurement(reference, 48000, settings.rate, 0);
    const auto shift = static_cast<long>(settings.delay) - std::lround(onset(aligned));
    for (unsigned ear = 0; ear < 2; ++ear) {
      co_await preparationCheckpoint(cancellation);
      const auto index = 2 * input + ear;
      const auto samples = assets::resampleMeasurement(paths[index], 48000, settings.rate, 0);
      auto &channel = channels[index];
      channel.resize(taps);
      for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto frame = static_cast<long>(i) + shift;
        if (frame >= 0 && static_cast<std::size_t>(frame) < taps)
          channel[frame] = static_cast<float>(samples[i] * gain);
      }
    }
  }
  co_return channels;
}

} // namespace pipetune
