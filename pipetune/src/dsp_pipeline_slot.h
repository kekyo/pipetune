/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#ifndef PIPETUNE_DSP_PIPELINE_SLOT_H
#define PIPETUNE_DSP_PIPELINE_SLOT_H

#include "pipetune/dsp_idle.h"
#include "pipetune/dsp_pipeline.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace pipetune {

/** Result of processing PCM with its exact pipeline generation. */
struct DspPipelineProcessResult {
  /** Processing status from the selected pipeline. */
  ProcessStatus status;
  /** Generation of the pipeline that processed the PCM. */
  std::uint64_t generation;
};

/** Result of processing PCM with automatic DSP suspension. */
struct DspIdleProcessResult {
  /** Processing status from the selected pipeline. */
  ProcessStatus status = ProcessStatus::invalidBuffer;
  /** Generation of the selected pipeline. */
  std::uint64_t generation = 0;
  /** DSP activity after processing this block. */
  DspActivity activity = DspActivity::bypassed;
};

/**
 * Owns one active DSP pipeline that a non-real-time thread may replace.
 *
 * Exactly one real-time thread may call process(). Replacement and destruction
 * must occur on one non-real-time thread. Superseded pipelines are reclaimed
 * only after the process callback no longer protects them.
 */
class DspPipelineSlot final {
public:
  /**
   * Creates a slot containing a prepared pipeline.
   *
   * @param initialPipeline Initial non-null pipeline.
   * @throws std::invalid_argument when initialPipeline is null.
   */
  explicit DspPipelineSlot(std::unique_ptr<DspPipeline> initialPipeline);

  /**
   * Releases active and superseded pipelines.
   *
   * No process() call may overlap destruction.
   */
  ~DspPipelineSlot();

  /** Slots cannot be copied. */
  DspPipelineSlot(const DspPipelineSlot &) = delete;
  /** Slots cannot be copy-assigned. */
  DspPipelineSlot &operator=(const DspPipelineSlot &) = delete;

  /**
   * Processes PCM with one complete active pipeline.
   *
   * This function performs no allocation, locking, or object destruction.
   *
   * @param planarSamples Contiguous channel-major samples.
   * @param channelCount Number of channels represented by the buffer.
   * @param frameCount Number of frames in each channel.
   * @param timeSeconds Monotonic stream time in seconds.
   * @return Processing status from the selected pipeline.
   */
  ProcessStatus process(std::span<float> planarSamples,
                        std::uint32_t channelCount, std::uint32_t frameCount,
                        double timeSeconds) noexcept;

  /**
   * Processes PCM and reports the exact selected pipeline generation.
   *
   * This function performs no allocation, locking, or object destruction.
   *
   * @param planarSamples Contiguous channel-major samples.
   * @param channelCount Number of channels represented by the buffer.
   * @param frameCount Number of frames in each channel.
   * @param timeSeconds Monotonic stream time in seconds.
   * @return Processing status and generation from one complete pipeline.
   */
  DspPipelineProcessResult
  processWithGeneration(std::span<float> planarSamples,
                        std::uint32_t channelCount, std::uint32_t frameCount,
                        double timeSeconds) noexcept;

  /**
   * Processes PCM while suspending native DSP after continuous silent input.
   *
   * Silence is detected from the exact sample bits before DSP processing.
   * Source-generated audio and effect tails continue through the configured
   * allowance, then fade to zero before the native engine is reset. A fully
   * silent block while sleeping does not invoke the native engine. The first
   * block containing a non-zero sample wakes and invokes DSP immediately.
   * This function performs no allocation, locking, or object destruction.
   *
   * @param planarSamples Contiguous channel-major samples.
   * @param channelCount Number of channels represented by the buffer.
   * @param frameCount Number of frames in each channel.
   * @param timeSeconds Monotonic stream time in seconds.
   * @param policy Valid automatic DSP suspension policy.
   * @return Processing status, pipeline generation, and resulting activity.
   */
  DspIdleProcessResult
  processWithIdle(std::span<float> planarSamples,
                  std::uint32_t channelCount, std::uint32_t frameCount,
                  double timeSeconds, const DspIdlePolicy &policy) noexcept;

  /**
   * Clears the active DSP's audio history after an input discontinuity.
   *
   * Call from the single audio processing thread while no process call is
   * running. The active preset, its generation, idle policy, and cumulative
   * performance counters remain unchanged. The next block starts a new idle
   * observation, even if the previous source had entered idle sleep.
   *
   * @return Status from resetting the selected DSP pipeline.
   */
  ProcessStatus resetProcessingState() noexcept;

  /** Applies parameter-only edits while retaining native history; false requests a prepared replacement. */
  bool updateParameters(const std::shared_ptr<const std::string> &recipe) { return current_->updateParameters(recipe); }
  /** Returns the accepted preset recipe on the control thread. */
  std::shared_ptr<const std::string> recipe() const noexcept {
    return (stagedPrevious_ ? stagedPrevious_ : current_)->recipe();
  }
  /** Changes pass-through while retaining the editable chain and native state. */
  void setMasterBypass(bool enabled) noexcept { masterBypass_.store(enabled); }
  /** Reports master bypass independently of local preset selection. */
  bool masterBypass() const noexcept { return masterBypass_.load(); }

  /** Returns the currently active DSP pipeline generation. */
  std::uint64_t activeGeneration() const noexcept;

  /**
   * Atomically activates a prepared replacement.
   *
   * Superseded objects are reclaimed here when the process callback has
   * released them; reclamation never occurs in process().
   * If a replacement is staged, this revises the tentative pipeline without
   * discarding its original rollback target or completing the transaction.
   *
   * @param replacement New non-null pipeline.
   * @throws std::invalid_argument when replacement is null.
   */
  void replace(std::unique_ptr<DspPipeline> replacement);

  /**
   * Builds a replacement from the active pipeline's retained recipe.
   *
   * @param options New maximum processing format.
   * @return Prepared replacement and warnings, or a diagnostic.
   */
  PipelineLoadResult
  rebuildActive(const PipelineBuildOptions &options) const;

  /**
   * Builds a replacement from the retained recipe using another backend.
   *
   * @param options New maximum processing format.
   * @param backend Validated backend for a preset pipeline.
   * @return Prepared replacement and warnings, or a diagnostic.
   */
  PipelineLoadResult
  rebuildActive(const PipelineBuildOptions &options,
                std::shared_ptr<const DspBackend> backend) const;

  /**
   * Captures the active recipe and prepares a replacement asynchronously.
   * @param options New maximum processing format.
   * @param backend Explicit backend, or null to retain the active backend.
   * @param cancellation Superseded preparation or shutdown notification.
   * @return Owned replacement; no active engine is retained while awaiting.
   * @remarks Protect this call against mutations, then release the lock before awaiting.
   */
  cardio::promise<PipelineLoadResult> rebuildActiveAsync(PipelineBuildOptions options,
      std::shared_ptr<const DspBackend> backend, cardio::cancellation cancellation) const;

  /**
   * Activates a replacement while retaining the previous pipeline.
   *
   * Exactly one staged replacement may exist until commitStaged() or
   * rollbackStaged() is called.
   *
   * @param replacement New non-null pipeline.
   * @throws std::invalid_argument when replacement is null.
   * @throws std::logic_error when a replacement is already staged.
   */
  void stageReplacement(std::unique_ptr<DspPipeline> replacement);

  /**
   * Makes the staged replacement permanent.
   *
   * @throws std::logic_error when no replacement is staged.
   */
  void commitStaged();

  /**
   * Atomically restores the pipeline retained by stageReplacement().
   *
   * @throws std::logic_error when no replacement is staged.
   */
  void rollbackStaged();

  /** Returns whether a rollback-capable replacement is staged. */
  bool hasStagedReplacement() const noexcept;

  /** Returns referenced asset source files. Call only on the replacement thread. */
  std::span<const std::filesystem::path> dependencyFiles() const noexcept;

  /** Returns active preset entries. Call only on the replacement thread. */
  std::span<const PresetEntry> presetEntries() const noexcept;

  /** Returns the active pipeline's enabled native DSP count. */
  std::size_t activePluginCount() const noexcept;

  /** Returns the active pipeline's aggregate latency in DSP frames. */
  std::uint32_t activeLatencyFrames() const noexcept;

  /** Returns the prepared processing width. Call only on the replacement thread. */
  std::uint32_t maxChannels() const noexcept;

  /** Returns the final preset output width. Call only on the replacement thread. */
  std::uint32_t outputChannelCount() const noexcept;

  /** Returns the active native backend, or no value for bypass. */
  std::optional<DspBackendKind> backendKind() const noexcept;

  /** Returns the active concrete native variant, or no value for bypass. */
  std::optional<DspBackendVariant> backendVariant() const noexcept;

  /** Returns cumulative native EffeTune processing counters. */
  DspPerformanceCounters performanceCounters() const noexcept;

private:
  friend class DspPipelineEdit;
  struct ProtectedPipelineSelection {
    DspPipeline *pipeline;
    std::uint64_t generation;
  };

  ProtectedPipelineSelection protectActive() noexcept;
  ProcessStatus processProtected(DspPipeline &pipeline,
                                 std::span<float> planarSamples,
                                 std::uint32_t channelCount,
                                 std::uint32_t frameCount,
                                 double timeSeconds) noexcept;
  void releaseActive() noexcept;
  void activate(DspPipeline *pipeline) noexcept;
  void reclaimSuperseded();

  std::atomic<bool> masterBypass_{false};
  std::unique_ptr<DspPipeline> current_;
  std::unique_ptr<DspPipeline> stagedPrevious_;
  std::vector<std::unique_ptr<DspPipeline>> superseded_;
  std::atomic<DspPipeline *> active_;
  std::atomic<DspPipeline *> hazard_;
  std::atomic<std::uint64_t> activationSequence_;
  std::atomic<std::uint64_t> processedFrames_;
  std::atomic<std::uint64_t> processingNanoseconds_;
  DspIdlePolicy idlePolicy_;
  std::uint64_t idleGeneration_;
  float idleSampleRate_;
  std::uint64_t silentInputFrames_;
  bool idleConfigured_;
  bool idleSleeping_;
};

} // namespace pipetune

#endif
