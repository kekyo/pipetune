/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include "effetune_backend_abi.h"
#include "engine.h"

#include <cstring>
#include <new>

// The upstream C handles index a private registry. Own the live engine here
// so that processing, asset updates and routing all address the same object.
struct pipetune_engine {
  effetune::Engine dsp;
};

struct pipetune_asset_change {
  effetune::Engine::InstanceAssetSnapshot snapshot;
  effetune::Engine::InstanceAssetUpdate update;
};

struct pipetune_route_change {
  effetune::Engine::PipelineTopologySnapshot topology;
  effetune::Engine::PipelineLatencySnapshot latency;
  effetune::Engine::PipelineLatencyUpdate update;
  bool reroute = false;
  effetune::Engine::LatencyChange compensation = effetune::Engine::LatencyChange::None;
};

static et_status captureRoute(pipetune_engine *engine, pipetune_route_change *change,
    const uint8_t *descriptor, uint32_t bytes) noexcept {
  change->reroute = descriptor != nullptr;
  if (change->reroute)
    return engine->dsp.capturePipelineTopology(descriptor, bytes, change->topology);
  change->compensation = engine->dsp.pipelineLatencyChange();
  if (change->compensation == effetune::Engine::LatencyChange::None) return ET_OK;
  return engine->dsp.capturePipelineLatencySnapshot(change->latency);
}

static et_status prepareRoute(pipetune_route_change *change) noexcept {
  if (change->reroute)
    return effetune::Engine::preparePipelineTopology(change->topology, change->update);
  if (change->compensation == effetune::Engine::LatencyChange::None) return ET_OK;
  return effetune::Engine::preparePipelineLatencyUpdate(change->latency, change->update);
}

static et_status publishRoute(pipetune_engine *engine, pipetune_route_change *change,
    uint32_t *gate) noexcept {
  if (change->reroute) {
    *gate = engine->dsp.topologyNeedsGate(change->topology, change->update);
    return engine->dsp.publishPipelineTopology(change->topology, change->update);
  }
  *gate = change->compensation == effetune::Engine::LatencyChange::Gate;
  if (change->compensation == effetune::Engine::LatencyChange::None)
    return engine->dsp.pipelineLatencyChange() == effetune::Engine::LatencyChange::None ? ET_OK : ET_ERR_STATE;
  return engine->dsp.applyPipelineLatencyUpdate(change->update);
}

static effetune::AssetBeginInfo assetInfo(const pipetune_effetune_asset_info_v1 &info) noexcept {
  return {info.channels, info.frames, info.topology, info.head_block, info.rate_divider,
          info.path_count, info.input_count, info.processing_channels, info.footprint_bytes, info.byte_size};
}

static et_status copyInitialAsset(pipetune_engine *engine, et_instance instance, uint32_t slot,
    const pipetune_effetune_asset_info_v1 *info, const uint8_t *payload, uint64_t bytes, uint32_t format) noexcept {
  if (!info || !payload || !bytes || bytes != info->byte_size) return ET_ERR_ARGS;
  auto *staging = engine->dsp.beginInstanceAsset(instance, slot, assetInfo(*info), 0.0);
  if (!staging) return ET_ERR_STATE;
  std::memcpy(staging, payload, info->byte_size);
  const auto result = engine->dsp.commitInstanceAsset(instance, slot, info->byte_size, format);
  if (result != ET_OK) engine->dsp.abortInstanceAsset(instance, slot);
  return result;
}

static et_status prepareAsset(pipetune_asset_change *change, const pipetune_effetune_asset_info_v1 *info,
    const uint8_t *payload, uint64_t bytes, uint32_t format) noexcept {
  if (!info && !payload && !bytes)
    return effetune::Engine::prepareInstanceAssetClear(change->snapshot, change->update);
  if (!info || !payload || !bytes || bytes != info->byte_size) return ET_ERR_ARGS;
  const auto status = effetune::Engine::prepareInstanceAssetUpdate(
      change->snapshot, assetInfo(*info), payload, info->byte_size, format, change->update);
  return change->update.hasPreparationError() ? ET_ERR_ARGS : status;
}

extern "C" const pipetune_live_api *pipetune_effetune_live_api_v1(uint32_t size) {
  static const pipetune_live_api api{
      .engineCreate = [] { return new (std::nothrow) pipetune_engine; },
      .engineDestroy = [](pipetune_engine *e) { delete e; },
      .enginePrepare = [](pipetune_engine *e, float rate, uint32_t channels, uint32_t frames, uint32_t bytes) {
        return e->dsp.prepare(rate, channels, frames, bytes);
      },
      .engineReset = [](pipetune_engine *e) { return e->dsp.reset(); },
      .instanceCreate = [](pipetune_engine *e, const char *name) { return e->dsp.createInstance(name); },
      .instanceReset = [](pipetune_engine *e, et_instance id) { return e->dsp.resetInstance(id); },
      .instanceSetParams = [](pipetune_engine *e, et_instance id, const float *p, uint32_t n, uint32_t hash, uint32_t at) {
        return e->dsp.setInstanceParams(id, p, n, hash, at);
      },
      .instanceSetParamBytes = [](pipetune_engine *e, et_instance id, const uint8_t *p, uint32_t n, uint32_t hash, uint32_t at) {
        return e->dsp.setInstanceParamBytes(id, p, n, hash, at);
      },
      .instanceAssetCopy = copyInitialAsset,
      .instanceAssetState = [](pipetune_engine *e, et_instance id, uint32_t slot) {
        return e->dsp.instanceAssetState(id, slot) & 0xffu;
      },
      .instanceProcess = [](pipetune_engine *e, et_instance id, float *audio, uint32_t width, uint32_t frames, double time) {
        return e->dsp.processInstance(id, audio, width, frames, time);
      },
      .arenaCombinedPtr = [](pipetune_engine *e) { return e->dsp.combined(); },
      .pipelineConfigure = [](pipetune_engine *e, const uint8_t *data, uint32_t bytes) {
        return e->dsp.configurePipeline(data, bytes);
      },
      .pipelineLatency = [](pipetune_engine *e) { return e->dsp.pipelineLatency(); },
      .pipelineProcess = [](pipetune_engine *e, uint32_t width, uint32_t frames, double time, uint32_t bypass) {
        return e->dsp.processPipeline(width, frames, time, bypass);
      },
      .newAsset = [] { return new (std::nothrow) pipetune_asset_change; },
      .deleteAsset = [](pipetune_asset_change *change) { delete change; },
      .captureAsset = [](pipetune_engine *e, et_instance id, pipetune_asset_change *change) {
        return e->dsp.captureInstanceAssetSnapshot(id, 0, change->snapshot, 0.0);
      },
      .prepareAsset = prepareAsset,
      .applyAsset = [](pipetune_engine *e, pipetune_asset_change *change) {
        return e->dsp.applyInstanceAssetUpdate(change->update, true);
      },
      .newRoute = [] { return new (std::nothrow) pipetune_route_change; },
      .deleteRoute = [](pipetune_route_change *change) { delete change; },
      .captureRoute = captureRoute,
      .prepareRoute = prepareRoute,
      .publishRoute = publishRoute};
  return size == sizeof(api) ? &api : nullptr;
}
