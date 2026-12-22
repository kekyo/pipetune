/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#ifndef PIPETUNE_EFFETUNE_BACKEND_ABI_H
#define PIPETUNE_EFFETUNE_BACKEND_ABI_H

#include <effetune/abi.h>

#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#define PIPETUNE_EFFETUNE_BACKEND_EXPORT                                 \
  __attribute__((used, visibility("default")))
#else
#define PIPETUNE_EFFETUNE_BACKEND_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Identifies the concrete instruction-set variant of a PipeTune-owned
 * EffeTune backend artifact.
 */
enum {
  /** Scalar PFFFT and the normal compiler optimization policy. */
  PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR = 0u,
  /** Architecture SIMD PFFFT and baseline auto-vectorization. */
  PIPETUNE_EFFETUNE_BACKEND_VARIANT_SIMD_BASELINE = 1u,
  /** x86-64-v3 auto-vectorization with the x86 PFFFT implementation. */
  PIPETUNE_EFFETUNE_BACKEND_VARIANT_X86_64_V3 = 2u,
  /** x86-64-v4 auto-vectorization with the x86 PFFFT implementation. */
  PIPETUNE_EFFETUNE_BACKEND_VARIANT_X86_64_V4 = 3u,
  /** Arm SVE auto-vectorization with the AArch64 PFFFT implementation. */
  PIPETUNE_EFFETUNE_BACKEND_VARIANT_ARM64_SVE = 4u
};

/**
 * Returns the concrete instruction-set variant of this backend artifact.
 *
 * @return One of the `PIPETUNE_EFFETUNE_BACKEND_VARIANT_*` constants.
 */
PIPETUNE_EFFETUNE_BACKEND_EXPORT uint32_t
pipetune_effetune_backend_variant(void);

/**
 * Describes one native EffeTune instance asset transfer.
 */
typedef struct pipetune_effetune_asset_info_v1 {
  /** Number of planar coefficient channels in the payload. */
  uint32_t channels;
  /** Number of coefficient frames per channel. */
  uint32_t frames;
  /** EffeTune impulse-response topology value. */
  uint32_t topology;
  /** Requested convolution head-block size. */
  uint32_t head_block;
  /** Convolution sample-rate divider. */
  uint32_t rate_divider;
  /** Number of matrix path records in the payload. */
  uint32_t path_count;
  /** Number of distinct matrix inputs. */
  uint32_t input_count;
  /** Number of audio channels processed by the instance. */
  uint32_t processing_channels;
  /** Conservative native allocation footprint in bytes. */
  uint32_t footprint_bytes;
  /** Exact payload byte count. */
  uint32_t byte_size;
} pipetune_effetune_asset_info_v1;

/**
 * Copies and commits one complete asset without exposing a native pointer.
 *
 * @param engine Native EffeTune engine handle.
 * @param instance Native EffeTune instance handle.
 * @param slot Asset slot to replace.
 * @param info Validated transfer metadata.
 * @param payload Complete asset payload owned by the caller.
 * @param payload_bytes Exact readable payload size.
 * @param format_tag EffeTune asset format identifier.
 * @return `ET_OK` on success, otherwise an EffeTune status code.
 * @remarks Call only on a candidate instance outside audio processing. Beginning
 * a transfer replaces its slot; a rejected commit aborts that candidate asset.
 * Keep the active pipeline separate until the complete candidate is ready.
 */
PIPETUNE_EFFETUNE_BACKEND_EXPORT et_status
pipetune_effetune_instance_asset_copy_v1(
    et_engine engine, et_instance instance, uint32_t slot,
    const pipetune_effetune_asset_info_v1 *info, const uint8_t *payload,
    uint64_t payload_bytes, uint32_t format_tag);

/** Opaque native engine. All operations on one engine are serialized by its owner. */
typedef struct pipetune_engine pipetune_engine;
/** One captured slot and its candidate or retired storage. */
typedef struct pipetune_asset_change pipetune_asset_change;
/** Opaque owner snapshot, planned compensation and retired delay lines. */
typedef struct pipetune_route_change pipetune_route_change;

/**
 * Private interface to the compiled variant's C++ engine.
 * Each handle belongs to the library returning this table. The caller retains
 * that library until the last change and engine have been destroyed.
 */
typedef struct pipetune_live_api {
  /** Allocate and release an engine on control. */
  pipetune_engine *(*engineCreate)(void);
  void (*engineDestroy)(pipetune_engine *);
  /** Prepare for the specified rate, planar width, block limit and telemetry capacity. */
  et_status (*enginePrepare)(pipetune_engine *, float, uint32_t, uint32_t, uint32_t);
  /** Discard processing history, retaining the preset. */
  et_status (*engineReset)(pipetune_engine *);
  /** Allocate a named instance on a stopped engine. */
  et_instance (*instanceCreate)(pipetune_engine *, const char *);
  /** Clear the given instance's history. */
  et_status (*instanceReset)(pipetune_engine *, et_instance);
  /** Stage packed floats and structured bytes with their layout hash and frame offset. */
  et_status (*instanceSetParams)(pipetune_engine *, et_instance, const float *, uint32_t, uint32_t, uint32_t);
  et_status (*instanceSetParamBytes)(pipetune_engine *, et_instance, const uint8_t *, uint32_t, uint32_t, uint32_t);
  /** Transfer a complete asset during initial preparation only. */
  et_status (*instanceAssetCopy)(pipetune_engine *, et_instance, uint32_t, const pipetune_effetune_asset_info_v1 *,
                                 const uint8_t *, uint64_t, uint32_t);
  /** Return the state of an asset slot, excluding diagnostic flags. */
  uint32_t (*instanceAssetState)(pipetune_engine *, et_instance, uint32_t);
  /** Run a single instance on planar samples with width, length and time in seconds. */
  et_status (*instanceProcess)(pipetune_engine *, et_instance, float *, uint32_t, uint32_t, double);
  /** Borrow the combined buffer until the next engine configuration. */
  float *(*arenaCombinedPtr)(pipetune_engine *);
  /** Configure a stopped pipeline from a complete binary routing descriptor. */
  et_status (*pipelineConfigure)(pipetune_engine *, const uint8_t *, uint32_t);
  /** Return the applied latency in DSP frames. */
  uint32_t (*pipelineLatency)(pipetune_engine *);
  /** Process the combined buffer with width, length, start time and bypass flag. */
  et_status (*pipelineProcess)(pipetune_engine *, uint32_t, uint32_t, double, uint32_t);
  /** Allocate and reclaim a change on control, even on rejection. */
  pipetune_asset_change *(*newAsset)(void);
  void (*deleteAsset)(pipetune_asset_change *);
  /** Capture slot zero between render calls, superseding older changes. */
  et_status (*captureAsset)(pipetune_engine *, et_instance, pipetune_asset_change *);
  /** Prepare off audio from the snapshot. Null metadata requests a clear. */
  et_status (*prepareAsset)(pipetune_asset_change *, const pipetune_effetune_asset_info_v1 *,
                            const uint8_t *, uint64_t, uint32_t);
  /** Consume a prepared change between render calls, preserving resident data on error. */
  et_status (*applyAsset)(pipetune_engine *, pipetune_asset_change *);
  /** Allocate or reclaim a routing or latency change on control. */
  pipetune_route_change *(*newRoute)(void);
  void (*deleteRoute)(pipetune_route_change *);
  /** Capture on the owner. A null descriptor selects latency-only reconciliation. */
  et_status (*captureRoute)(pipetune_engine *, pipetune_route_change *, const uint8_t *, uint32_t);
  /** Allocate and plan delay lines using only captured state. */
  et_status (*prepareRoute)(pipetune_route_change *);
  /** Publish on the owner, setting the last argument when the output needs a fade. */
  et_status (*publishRoute)(pipetune_engine *, pipetune_route_change *, uint32_t *);
} pipetune_live_api;

/**
 * Retrieve the immutable table for this backend.
 * @param size Expected table size in bytes.
 * @return The table, or null for an incompatible caller.
 */
PIPETUNE_EFFETUNE_BACKEND_EXPORT const pipetune_live_api *pipetune_effetune_live_api_v1(uint32_t size);

#ifdef __cplusplus
}
#endif

#endif
