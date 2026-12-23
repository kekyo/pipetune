/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#ifndef PIPETUNE_GENERATED_FIR_ASSET_H
#define PIPETUNE_GENERATED_FIR_ASSET_H

#include "prepared_dsp_asset.h"
#include "ir_asset_loader.h"

#include <yyjson.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pipetune {

struct DspBackendApi;
struct CrosstalkMeasurements;
struct BassManagementConfig;


/**
 * Prepares or reuses the four responses for a supported stereo pair.
 * @param parameters Preset settings retained until completion.
 * @param sampleRate Supported playback rate in Hz.
 * @param cache Prepared filter storage, retained by the caller.
 * @param cancellation Superseded edit or shutdown notification.
 * @param maximumMemoryBytes Combined process asset limit.
 * @return The prepared filters and their cache or preparation diagnostics.
 */
cardio::promise<IrAssetLoadResult> loadVirtualSpeakersAsync(yyjson_val *parameters, std::uint32_t sampleRate,
    const AssetCacheOptions &cache, cardio::cancellation cancellation, std::uint64_t maximumMemoryBytes);

PreparedDspAsset designCrosstalkAsset(const CrosstalkMeasurements &measurements,
                                      yyjson_val *parameters, float sampleRate,
                                      std::uint32_t processingChannels);

PreparedDspAsset designBassManagementAsset(
    const BassManagementConfig &config, float sampleRate,
    std::uint32_t maxFrames, const DspBackendApi &api);

bool supportsGeneratedFirAsset(std::string_view displayName) noexcept;

PreparedDspAsset designGeneratedFirAsset(
    std::string_view displayName, yyjson_val *parameters, float sampleRate,
    std::uint32_t processingChannels, const DspBackendApi &api);

} // namespace pipetune

#endif
