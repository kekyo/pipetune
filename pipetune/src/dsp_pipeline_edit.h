/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#ifndef PIPETUNE_DSP_PIPELINE_EDIT_H
#define PIPETUNE_DSP_PIPELINE_EDIT_H

#include "dsp_pipeline_slot.h"

namespace pipetune {

/** Synchronous handoff to the thread that renders the active pipeline. */
struct DspOwner {
  using Task = void (*)(void *) noexcept; /**< A single allocation-free operation. */
  void *context = nullptr; /**< Host connection, unused for single-threaded drivers. */
  bool (*dispatch)(void *, Task, void *) = nullptr; /**< Runs a task between blocks and returns after completion. */

  /** Executes a bounded operation on the owner, or directly when already exclusive. */
  template<class Operation>
  bool run(Operation operation) const {
    if (!dispatch) {
      operation();
      return true;
    }
    return dispatch(context, [](void *data) noexcept { (*static_cast<Operation *>(data))(); }, &operation);
  }
};

/** One proposed change. Only control-side copies survive asynchronous preparation. */
class DspPipelineEdit final {
public:
  /** Captures a slot's identity, configuration and dependency fingerprints under the mutation lock. */
  explicit DspPipelineEdit(const DspPipelineSlot &slot);
  /** Releases prepared or retired storage on the control thread. */
  ~DspPipelineEdit();

  /**
   * Prepares one independently applicable change without borrowing the running engine.
   * @param recipe Remote JSON, or null to reload the active preset from disk.
   * @param path Preset to read when recipe is null.
   * @param cancellation Superseding configuration or shutdown.
   * @return False when the caller should use normal pipeline construction.
   */
  cardio::promise<bool> prepare(std::shared_ptr<const std::string> recipe,
      std::filesystem::path path, cardio::cancellation cancellation);

  /**
   * Applies the candidate under the mutation lock after request generation validation.
   * @param slot Current pipeline owner.
   * @param owner Serialized access to the engine, direct for single-threaded tests.
   * @param cancellation Checked immediately before publication.
   * @return True only when the new configuration is active.
   */
  bool commit(DspPipelineSlot &slot, DspOwner owner, cardio::cancellation cancellation);

private:
  friend class DspPipeline;
  struct Data;
  std::unique_ptr<Data> data_;
  static cardio::promise<PipelineLoadResult> build(std::shared_ptr<const std::string>,
      PipelineBuildOptions, std::shared_ptr<const DspBackend>, PipelineLoadContext, cardio::cancellation, Data *);
};

} // namespace pipetune
#endif
