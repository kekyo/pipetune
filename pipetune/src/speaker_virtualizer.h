/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#ifndef PIPETUNE_SPEAKER_VIRTUALIZER_H
#define PIPETUNE_SPEAKER_VIRTUALIZER_H

#include <cardio.h>
#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace pipetune {

/** Acoustic parameters used to build a pair of virtual speakers. */
struct VirtualSpeakerSettings {
  std::uint32_t rate; /**< Playback rate in Hz. */
  std::string_view head; /**< Identifier in the installed SADIE II selection. */
  unsigned angle; /**< Azimuth per speaker, in degrees from the center. */
  double size; /**< Head size as a percentage of measured interaural delay. */
  double tone; /**< Amount of minimum-phase tonal correction in percent. */
  double room; /**< Amount of early and diffuse reflections in percent. */
  double decay; /**< Reverberation time in milliseconds. */
  std::uint32_t delay; /**< Fixed delay in playback frames. */
};

/**
 * Designs the four true-stereo responses off the audio thread.
 * @param settings Validated acoustic controls, retained by the caller.
 * @param data Installed EffeTune measurement module, read strictly as data.
 * @param cancellation Superseded preparation or shutdown token.
 * @return LL, LR, RL and RR coefficients at the playback rate.
 * @throws std::invalid_argument Missing or malformed head responses.
 * @throws cardio::canceled_exception Preparation was superseded.
 */
cardio::promise<std::array<std::vector<float>, 4>> designVirtualSpeakers(
    const VirtualSpeakerSettings &settings, std::span<const std::uint8_t> data, cardio::cancellation cancellation);

} // namespace pipetune
#endif
