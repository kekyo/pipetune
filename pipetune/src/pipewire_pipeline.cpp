/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include "pipetune/pipewire_pipeline.h"

#include "active_preset_file_monitor.h"
#include "audio_bridge.h"
#include "dsp_backend_runtime.h"
#include "dsp_catalog.h"
#include "dsp_idle_runtime_state.h"
#include "dsp_pipeline_slot.h"
#include "dsp_pipeline_edit.h"
#include "filter_graph_properties.h"
#include "input_telemetry.h"
#include "output_peak_telemetry.h"
#include "output_distribution.h"
#include "pipewire_buffer_io.h"
#include "pipewire_direct_output.h"
#include "pipewire_latency.h"
#include "pipewire_output_inventory.h"
#include "pipewire_output_paths.h"
#include "pipewire_output_volume.h"
#include "pipewire_stream_flags.h"
#include "pipetune/control_protocol.h"
#include "pipetune/control_socket.h"
#include "sample_rate_converter.h"
#include "remote_server.h"
#include "preparation_generation.h"
#include "preparation_dispatcher.h"
#include "preparation_termination.h"

#include <pipewire/pipewire.h>
#include <pipewire/data-loop.h>
#include <pipewire/impl-module.h>
#include <spa/buffer/buffer.h>
#include <spa/param/audio/raw-utils.h>
#include <spa/param/buffers.h>
#include <spa/param/format.h>
#include <spa/param/latency-utils.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <climits>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pipetune {

constexpr auto kSampleBytes = std::uint32_t{sizeof(float)};
constexpr auto kReadinessTimeoutSeconds = std::time_t{5};
constexpr auto kMinimumGraphSampleRate = std::uint32_t{8000};
constexpr auto kMaximumGraphSampleRate = std::uint32_t{768000};
constexpr auto kPipelineTransitionSilenceMilliseconds = std::uint32_t{20};
constexpr auto kPipelineTransitionFadeMilliseconds = std::uint32_t{5};

static std::uint32_t pipelineTransitionSilenceFrames(
    std::uint32_t sampleRate) noexcept {
  return static_cast<std::uint32_t>(
      (static_cast<std::uint64_t>(sampleRate) *
           kPipelineTransitionSilenceMilliseconds +
       999) /
      1000);
}

static std::uint32_t pipelineTransitionFadeFrames(
    std::uint32_t sampleRate) noexcept {
  return static_cast<std::uint32_t>(
      (static_cast<std::uint64_t>(sampleRate) *
           kPipelineTransitionFadeMilliseconds +
       999) /
      1000);
}

struct PipeWireRuntime;

struct StreamCallbackContext {
  PipeWireRuntime *runtime;
  bool input;
};

static constexpr std::uint32_t kStartOutputTransition = 1U;
static constexpr std::uint32_t kResetOutputTransition = 2U;
static constexpr std::uint32_t kResetSourceHistory = 4U;

static bool backendDiscoveryWasSupplied(
    const DspBackendLoadResult &result) {
  return result.backend != nullptr || !result.attemptedPath.empty() ||
         !result.cpuRequirement.empty() || !result.error.empty();
}

static DspBackends resolveRuntimeBackends(
    const PipeWirePipelineOptions &options) {
  if (!backendDiscoveryWasSupplied(options.dspBackends.scalar) &&
      !backendDiscoveryWasSupplied(options.dspBackends.simd)) {
    return discoverDspBackends();
  }
  return options.dspBackends;
}

// A complete channel-width-dependent bridge is prepared off the data loop.
// Ownership changes only after both streams have stopped their callbacks.
struct PipeWireAudioBuffers {
  const std::uint32_t channels;
  const std::uint32_t outputChannels;
  PlanarAudioRing ring;
  PlanarSampleRateConverter inputRateConverter;
  PlanarSampleRateConverter outputRateConverter;
  std::vector<float> inputScratch;
  std::vector<float> dspScratch;
  std::vector<float> convertedScratch;
  std::vector<float> outputScratch;

  PipeWireAudioBuffers(std::uint32_t channels, std::uint32_t outputChannels,
      std::uint32_t capacity, std::uint32_t frames)
      : channels(channels), outputChannels(outputChannels), ring(channels, capacity), inputRateConverter(channels, frames),
        outputRateConverter(channels, frames), inputScratch(static_cast<std::size_t>(channels) * frames),
        dspScratch(inputScratch.size()), convertedScratch(inputScratch.size()), outputScratch(inputScratch.size()) {}
};

struct PipeWireRuntime {
  DspPipelineSlot pipeline;
  PipeWirePipelineOptions options;
  std::string singleOutputDescription;
  PipeWireRunMode mode;
  std::unique_ptr<PipeWireAudioBuffers> audioBuffers;
  AudioBridgeLatencyController bridgeLatency;
  PipeWireLatencyState latencyState;
  AudioTransitionSilencer outputTransitionSilencer;
  std::atomic<std::uint32_t> pendingAudioTransition{0};
  std::atomic<std::uint64_t> processingErrors;
  InputTelemetry inputTelemetry;
  OutputPeakTelemetry outputPeakTelemetry;
  OutputPeakTelemetry mixedOutputPeakTelemetry;
  pw_stream *mixedOutputStream = nullptr;
  spa_hook mixedOutputListener = {};
  std::atomic<bool> rateBridgeReady;
  std::atomic<bool> inputFormatNegotiated;
  std::atomic<std::uint32_t> dspSampleRate;
  std::atomic<std::uint32_t> inputStreamSampleRate;
  std::atomic<std::uint32_t> outputStreamSampleRate;
  std::atomic<std::uint32_t> graphSampleRate;
  std::atomic<std::uint32_t> pipeWireDspLatencyFrames;
  std::uint32_t rateBridgeStreamRate;
  std::uint32_t rateBridgeDspRate;
  bool silenceNextRateBridge;
  std::uint64_t processedInputFrames;
  DspIdleRuntimeState dspIdleState;
  ProcessingMode processingMode;
  std::string activePreset;
  std::string configurationError;
  std::atomic<std::uint64_t> configurationRevision;
  bool presetReloadPending;
  DspBackendRuntimeState dspBackendState;
  std::mutex pipelineMutationMutex;
  PreparationGeneration preparationGeneration;
  std::mutex dspBackendStateMutex;
  std::mutex rateStateMutex;
  std::mutex rateRequestMutex;
  std::optional<cardio::promise_source<void>> rateRequestCompletion;
  cardio::cancellation rateRequestCancellation;
  SampleRatePolicy configuredRatePolicy;
  SampleRatePolicy pendingRatePolicy;
  bool rateTransitioning;
  bool rateRequestPending;
  bool rateRequestCompleted;
  std::string rateRequestError;
  std::string rateError;
  std::unique_ptr<ActivePresetFileMonitor> presetFileMonitor;
  std::unique_ptr<RemoteServer> remoteEditor;
  std::unique_ptr<ControlServer> controlServer;
  pw_main_loop *mainLoop;
  pw_context *context;
  pw_core *core;
  pw_stream *inputStream;
  pw_stream *outputStream;
  spa_source *rateChangeSource;
  spa_source *latencyUpdateSource;
  spa_source *timeoutSource;
  spa_source *outputPeakSource;
  spa_source *interruptSource;
  spa_source *terminateSource;
  pw_stream_events inputEvents;
  pw_stream_events outputEvents;
  spa_hook inputListener;
  spa_hook outputListener;
  StreamCallbackContext inputContext;
  StreamCallbackContext outputContext;
  bool inputListenerInstalled;
  bool outputListenerInstalled;
  bool inputReady;
  bool outputReady;
  bool inputFormatReady;
  bool outputFormatReady;
  bool inputAlwaysProcess;
  bool readyNotified;
  bool completed;
  std::string error;
  PipeWireOutputInventoryPtr outputInventory;
  OutputInventoryResult availableOutputs;
  PipeWireOutputPathsPtr outputPaths;
  std::vector<PipeWireOutputPath> outputPathSnapshots;
  // The PipeWire loop owns inventory updates; the control thread copies a
  // complete snapshot under this mutex. Audio callbacks never acquire it.
  std::mutex outputStateMutex;
  bool outputInventoryReady = false;
  std::uint64_t outputInventoryRevision = 0;
  enum class ProfilePhase { idle, applying, settling, prepared, restoring };
  struct ProfileInputState {
    OutputCardIdentity card;
    std::vector<PipeWireInputRouteSnapshot> routes;
  };
  struct ProfileTransition {
    ProfilePhase phase = ProfilePhase::idle;
    std::vector<OutputProfileSelection> requested;
    std::vector<OutputProfileSelection> previous;
    std::vector<ProfileInputState> previousInputs;
    std::vector<OutputProfileSelection> missingRestorations;
    std::vector<std::pair<OutputCardIdentity, std::vector<std::uint64_t>>> replacedNodeSerials;
    std::string failure;
    std::vector<OutputCardIdentity> routeRestorationRequested;
    unsigned inputSettleAttempts = 0;
  } profileTransition;
  std::vector<OutputProfileSelection> pendingProfileRestorations;
  std::vector<std::pair<OutputCardIdentity, std::string>> requestedProfileRestorations;
  std::vector<std::uint64_t> pendingProfileOldNodeSerials;
  std::vector<PipeWireInputRouteSnapshot> pendingProfileInputRoutes;
  bool pendingInputRestoreScheduled = false;
  unsigned pendingInputRestoreAttempts = 0;
  OutputProfileSelection pendingPreviousProfile;
  bool pendingProfileRollback = false;
  std::atomic<bool> pendingProfileRestoreActive{false};
  std::atomic<bool> profileRestoreDecisionPending{false};
  bool pendingProfileSettling = false;
  bool pendingProfileTargetObserved = false;
  unsigned pendingProfileRetryCount = 0;
  std::string pendingProfileRestoreError;
  std::mutex profileRequestMutex;
  std::optional<cardio::promise_source<void>> profileRequestCompletion;
  std::vector<OutputProfileSelection> profileRequestSelections;
  std::optional<std::uint64_t> profileRequestInventoryRevision;
  enum class ProfileRequestAction { apply, verify, rollback, finalize };
  ProfileRequestAction profileRequestAction = ProfileRequestAction::apply;
  std::string profileRequestError;
  spa_source *profileChangeSource = nullptr;
  PipeWireDirectOutputPtr directOutput;
  PipeWireOutputVolumePtr outputVolume;
  std::atomic<bool> physicalVolumeReady{true};
  std::string directOutputArguments;
  pw_impl_module *outputDistribution = nullptr;
  bool waitingForVirtualBus = false;
  spa_hook outputDistributionListener = {};
  spa_source *outputGraphSource = nullptr;
  std::string outputDistributionArguments;
  std::uint64_t outputPolicyGeneration = 0;
  bool outputPolicyReset = false;
  bool outputRateMismatch = false;
  std::uint64_t retiredOutputRateSerial = 0;
  float masterVolume = 1.0F;
  bool masterMute = false;
  bool masterControlsInitialized = false;
  bool publishingMasterVolume = false;
  std::mutex outputRequestMutex;
  std::optional<cardio::promise_source<void>> outputRequestCompletion;
  std::atomic<bool> outputTransitionActive{false};
  std::optional<OutputConfiguration> requestedOutput;
  std::optional<std::uint64_t> requestedOutputRevision;
  std::optional<std::filesystem::path> requestedOutputPreset;
  std::unique_ptr<DspPipeline> requestedOutputPipeline;
  bool outputRequestCompleted = false;
  // Local preset selection resumes processing only after its new graph commits.
  bool resumeDspOnOutputCommit = false;
  std::atomic<bool> outputRequestsStopped{false};
  std::string outputRequestError;
  spa_source *outputChangeSource = nullptr;
  spa_source *outputChangeTimer = nullptr;
  // Main-loop-owned rollback state. A control request remains outstanding until
  // the new streams, or the restored old streams, have negotiated their format.
  std::optional<OutputConfiguration> previousOutput;
  std::unique_ptr<PipeWireAudioBuffers> previousAudioBuffers;
  std::uint32_t previousOutputWidth = 0;
  std::uint32_t previousOutputRate = 0;
  ProcessingMode previousProcessingMode = ProcessingMode::bypass;
  std::string previousPreset;
  std::string previousConfigurationError;
  bool previousPresetReloadPending = false;
  std::uint64_t retiredOverrunFrames = 0;
  std::uint64_t retiredUnderrunFrames = 0;
  std::string outputFailure;
  bool outputRollingBack = false;

  PipeWireRuntime(std::unique_ptr<DspPipeline> preparedPipeline,
                  const PipeWirePipelineOptions &runtimeOptions,
                  PipeWireRunMode runtimeMode)
      : pipeline(std::move(preparedPipeline)), options(runtimeOptions),
        singleOutputDescription(runtimeOptions.outputConfiguration.mode == OutputMode::single
            ? runtimeOptions.filterDescription : "PipeTune Processed Audio"),
        mode(runtimeMode),
        audioBuffers(std::make_unique<PipeWireAudioBuffers>(runtimeOptions.inferChannelsFromPreset
            ? pipeline.maxChannels() : runtimeOptions.channelCount,
            runtimeOptions.inferChannelsFromPreset ? pipeline.outputChannelCount() : runtimeOptions.channelCount,
            runtimeOptions.ringCapacityFrames, runtimeOptions.maxFrames)),
        bridgeLatency(), latencyState(), outputTransitionSilencer(0),
        processingErrors(0), inputTelemetry(), outputPeakTelemetry(),
        rateBridgeReady(false), inputFormatNegotiated(false),
        dspSampleRate(runtimeOptions.dspSampleRate),
        inputStreamSampleRate(0), outputStreamSampleRate(0),
        graphSampleRate(0),
        pipeWireDspLatencyFrames(pipeline.activeLatencyFrames()),
        rateBridgeStreamRate(0), rateBridgeDspRate(0),
        silenceNextRateBridge(false), processedInputFrames(0),
        dspIdleState(runtimeOptions.dspIdlePolicy,
                     runtimeOptions.initialPresetPath.empty()
                         ? DspActivity::bypassed
                         : DspActivity::active),
        processingMode(runtimeOptions.initialPresetPath.empty()
                           ? ProcessingMode::bypass
                           : ProcessingMode::preset),
        activePreset(runtimeOptions.initialPresetPath.string()),
        configurationError(runtimeOptions.initialConfigurationError),
        configurationRevision(0), presetReloadPending(false),
        dspBackendState(makeDspBackendRuntimeState(
            resolveRuntimeBackends(runtimeOptions),
            runtimeOptions.configuredDspBackend,
            runtimeOptions.configuredDspSimdVariant)),
        pipelineMutationMutex(), dspBackendStateMutex(), rateStateMutex(),
        rateRequestMutex(), rateRequestCompletion(),
        configuredRatePolicy(runtimeOptions.ratePolicy),
        pendingRatePolicy(defaultSampleRatePolicy()),
        rateTransitioning(
            runtimeOptions.ratePolicy.mode == SampleRateMode::fixed &&
            runtimeOptions.ratePolicy.fixedRate != runtimeOptions.dspSampleRate),
        rateRequestPending(false), rateRequestCompleted(false),
        rateRequestError(), rateError(), presetFileMonitor(), controlServer(),
        mainLoop(nullptr),
        context(nullptr), core(nullptr), inputStream(nullptr),
        outputStream(nullptr), rateChangeSource(nullptr),
        latencyUpdateSource(nullptr), timeoutSource(nullptr),
        outputPeakSource(nullptr),
        interruptSource(nullptr), terminateSource(nullptr),
        inputEvents{}, outputEvents{}, inputListener{}, outputListener{},
        inputContext{this, true}, outputContext{this, false},
        inputListenerInstalled(false), outputListenerInstalled(false),
        inputReady(false), outputReady(false), inputFormatReady(false),
        outputFormatReady(false), inputAlwaysProcess(true),
        readyNotified(false), completed(false), error() {
    masterControlsInitialized = options.virtualOutput;
    if (processingMode == ProcessingMode::preset &&
        (!dspBackendState.effectiveBackend.has_value() ||
         !dspBackendState.effectiveVariant.has_value() ||
         pipeline.backendVariant() != dspBackendState.effectiveVariant)) {
      throw std::invalid_argument(
          "initial preset pipeline does not match the effective DSP backend");
    }
  }

  ~PipeWireRuntime() {
    preparationGeneration.shutdown();
    controlServer.reset();
    presetFileMonitor.reset();
    outputInventory.reset();
    outputPaths.reset();
    // Capture triggers the output from the data loop. Stop those callbacks
    // before releasing the stream that they may still be using.
    if (inputStream != nullptr) static_cast<void>(pw_stream_set_active(inputStream, false));
    if (outputStream != nullptr) {
      if (outputListenerInstalled) {
        spa_hook_remove(&outputListener);
      }
      pw_stream_destroy(outputStream);
    }
    if (inputStream != nullptr) {
      if (inputListenerInstalled) {
        spa_hook_remove(&inputListener);
      }
      pw_stream_destroy(inputStream);
    }
    if (mixedOutputStream != nullptr) {
      spa_hook_remove(&mixedOutputListener);
      pw_stream_destroy(mixedOutputStream);
    }
    directOutput.reset();
    outputVolume.reset();
    if (outputDistribution != nullptr) {
      spa_hook_remove(&outputDistributionListener);
      pw_impl_module_destroy(outputDistribution);
    }
    if (core != nullptr) {
      pw_core_disconnect(core);
    }
    if (context != nullptr) {
      pw_context_destroy(context);
    }
    if (mainLoop != nullptr) {
      auto *loop = pw_main_loop_get_loop(mainLoop);
      if (outputChangeSource != nullptr) pw_loop_destroy_source(loop, outputChangeSource);
      if (profileChangeSource != nullptr) pw_loop_destroy_source(loop, profileChangeSource);
      if (outputChangeTimer != nullptr) pw_loop_destroy_source(loop, outputChangeTimer);
      if (outputGraphSource != nullptr) pw_loop_destroy_source(loop, outputGraphSource);
      if (rateChangeSource != nullptr) {
        pw_loop_destroy_source(loop, rateChangeSource);
      }
      if (latencyUpdateSource != nullptr) {
        pw_loop_destroy_source(loop, latencyUpdateSource);
      }
      if (timeoutSource != nullptr) {
        pw_loop_destroy_source(loop, timeoutSource);
      }
      if (outputPeakSource != nullptr) {
        pw_loop_destroy_source(loop, outputPeakSource);
      }
      if (interruptSource != nullptr) {
        pw_loop_destroy_source(loop, interruptSource);
      }
      if (terminateSource != nullptr) {
        pw_loop_destroy_source(loop, terminateSource);
      }
      pw_main_loop_destroy(mainLoop);
    }
  }
};

static std::uint32_t transitionSampleRate(
    const PipeWireRuntime &runtime) noexcept {
  const auto outputRate =
      runtime.outputStreamSampleRate.load(std::memory_order_acquire);
  if (outputRate != 0) {
    return outputRate;
  }
  const auto inputRate =
      runtime.inputStreamSampleRate.load(std::memory_order_acquire);
  return inputRate == 0
      ? runtime.dspSampleRate.load(std::memory_order_acquire) : inputRate;
}

static void startOutputTransition(PipeWireRuntime &runtime) noexcept {
  // State and format notifications run on the main loop, whereas RT_PROCESS
  // callbacks own the audio history. Defer its mutation to the data loop.
  runtime.pendingAudioTransition.fetch_or(kStartOutputTransition,
                                          std::memory_order_release);
}

static void resetOutputTransition(PipeWireRuntime &runtime) noexcept {
  // A disconnected output must forget its last sample rather than fading
  // audio from a previous activation into the next source.
  runtime.pendingAudioTransition.fetch_or(kResetOutputTransition,
                                          std::memory_order_release);
}

static void resetSourceHistory(PipeWireRuntime &runtime) noexcept {
  runtime.pendingAudioTransition.fetch_or(
      kResetOutputTransition | kResetSourceHistory, std::memory_order_release);
}

static bool applyPendingAudioTransition(PipeWireRuntime &runtime) noexcept {
  const auto pending = runtime.pendingAudioTransition.exchange(
      0, std::memory_order_acq_rel);
  if (pending == 0) return true;

  static_cast<void>(runtime.audioBuffers->ring.discardQueuedFrames());
  runtime.bridgeLatency.reset();
  const auto sampleRate = transitionSampleRate(runtime);
  if ((pending & kResetOutputTransition) != 0) {
    runtime.outputTransitionSilencer.reset(
        pipelineTransitionSilenceFrames(sampleRate),
        pipelineTransitionFadeFrames(sampleRate));
  } else {
    runtime.outputTransitionSilencer.start(
        pipelineTransitionSilenceFrames(sampleRate),
        pipelineTransitionFadeFrames(sampleRate));
  }
  if ((pending & kResetSourceHistory) == 0) return true;

  // No silence frames arrive while the graph is stopped, so DSP idle timeout
  // cannot drain delay lines. Reset them before processing a new activation,
  // together with converter history even when its rates have not changed.
  const auto streamRate = runtime.inputStreamSampleRate.load(std::memory_order_acquire);
  const auto dspRate = runtime.dspSampleRate.load(std::memory_order_acquire);
  if (!runtime.rateBridgeReady.load(std::memory_order_acquire) ||
      streamRate == 0 || dspRate == 0) {
    runtime.pendingAudioTransition.fetch_or(pending, std::memory_order_release);
    return false;
  }
  const auto resetStatus = runtime.pipeline.resetProcessingState();
  const auto inputError = runtime.audioBuffers->inputRateConverter.configure(streamRate, dspRate);
  const auto outputError = runtime.audioBuffers->outputRateConverter.configure(dspRate, streamRate);
  if (resetStatus != ProcessStatus::ok || inputError != 0 || outputError != 0) {
    runtime.processingErrors.fetch_add(1, std::memory_order_relaxed);
    runtime.pendingAudioTransition.fetch_or(pending, std::memory_order_release);
    return false;
  }
  clearOutputPeaks(runtime.outputPeakTelemetry);
  return true;
}

struct PipeWireLibraryScope {
  PipeWireLibraryScope() { pw_init(nullptr, nullptr); }
  ~PipeWireLibraryScope() { pw_deinit(); }
};

static PipeWireRunResult validationError(std::string message) {
  return {.success = false,
          .error = std::move(message),
          .overrunFrames = 0,
          .underrunFrames = 0,
          .processingErrors = 0};
}

static std::string systemError(std::string_view operation, int result) {
  const auto errorNumber = result < 0 ? -result : errno;
  return std::string(operation) + ": " + std::strerror(errorNumber);
}

static std::int64_t currentMonotonicNanoseconds() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

static std::uint64_t currentUnixMilliseconds() noexcept {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

static void requestControlStatusUpdate(PipeWireRuntime &runtime) {
  publishControlStatus(runtime.controlServer.get());
}

static void outputPeaksTimedOut(void *data, std::uint64_t) {
  auto &runtime = *static_cast<PipeWireRuntime *>(data);
  const auto dspChanged = publishOutputPeaks(runtime.outputPeakTelemetry);
  const auto mixedChanged = publishOutputPeaks(runtime.mixedOutputPeakTelemetry);
  if (dspChanged || mixedChanged)
    requestControlStatusUpdate(runtime);
}

static void completePendingRateRequest(PipeWireRuntime &runtime,
                                       std::string error) {
  {
    auto lock = std::scoped_lock(runtime.rateRequestMutex);
    if (!runtime.rateRequestPending || runtime.rateRequestCompleted) {
      return;
    }
    runtime.rateRequestError = std::move(error);
    runtime.rateRequestCompleted = true;
    if (runtime.rateRequestCompletion) runtime.rateRequestCompletion->try_resolve();
  }
}

static void failRuntime(PipeWireRuntime &runtime, std::string message) {
  if (runtime.previousOutput.has_value() && !runtime.outputRollingBack) {
    runtime.outputFailure = std::move(message);
    pw_loop_signal_event(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeSource);
    return;
  }
  if (!runtime.error.empty()) {
    return;
  }
  runtime.error = std::move(message);
  runtime.preparationGeneration.shutdown();
  completePendingRateRequest(runtime, runtime.error);
  {
    auto lock = std::scoped_lock(runtime.profileRequestMutex);
    runtime.profileRequestError = runtime.error;
    if (runtime.profileRequestCompletion) runtime.profileRequestCompletion->try_resolve();
  }
  {
    auto lock = std::scoped_lock(runtime.outputRequestMutex);
    runtime.outputRequestError = runtime.error;
    runtime.outputRequestCompleted = true;
    runtime.outputRequestsStopped = true;
    if (runtime.outputRequestCompletion) runtime.outputRequestCompletion->try_resolve();
  }
  if (runtime.mainLoop != nullptr) {
    pw_main_loop_quit(runtime.mainLoop);
  }
}

static bool publishPipeWireLatencyDirection(
    PipeWireRuntime &runtime, spa_direction direction,
    bool includeProcessLatency) {
  auto *stream = direction == SPA_DIRECTION_OUTPUT
                     ? runtime.outputStream
                     : runtime.inputStream;
  if (stream == nullptr) {
    return true;
  }

  auto storage = std::array<std::uint8_t, 1024>{};
  auto builder = spa_pod_builder{};
  spa_pod_builder_init(&builder, storage.data(), storage.size());
  auto parameters = std::array<const spa_pod *, 2>{};
  auto parameterCount = std::uint32_t{0};
  const auto latency = runtime.latencyState.propagatedLatency(direction);
  parameters[parameterCount] =
      spa_latency_build(&builder, SPA_PARAM_Latency, &latency);
  if (parameters[parameterCount] == nullptr) {
    failRuntime(runtime, "cannot build PipeWire Latency parameter");
    return false;
  }
  ++parameterCount;
  if (includeProcessLatency) {
    // pw_stream exposes ProcessLatency starting with PipeWire 1.4. Latency is
    // published alongside it so older versions still receive the total delay.
    const auto processLatency = runtime.latencyState.processLatency();
    parameters[parameterCount] = spa_process_latency_build(
        &builder, SPA_PARAM_ProcessLatency, &processLatency);
    if (parameters[parameterCount] == nullptr) {
      failRuntime(runtime,
                  "cannot build PipeWire ProcessLatency parameter");
      return false;
    }
    ++parameterCount;
  }

  const auto result =
      pw_stream_update_params(stream, parameters.data(), parameterCount);
  if (result < 0) {
    failRuntime(runtime,
                systemError("cannot update PipeWire latency", result));
    return false;
  }
  return true;
}

static bool publishPipeWireLatencies(PipeWireRuntime &runtime) {
  const auto inputRate =
      runtime.inputStreamSampleRate.load(std::memory_order_acquire);
  const auto outputRate =
      runtime.outputStreamSampleRate.load(std::memory_order_acquire);
  if (!runtime.inputFormatReady || !runtime.outputFormatReady ||
      !runtime.rateBridgeReady.load(std::memory_order_acquire) ||
      inputRate == 0 || inputRate != outputRate) {
    return true;
  }
  const auto processLatency = calculatePipeWireProcessLatency(
      runtime.pipeWireDspLatencyFrames.load(std::memory_order_acquire),
      runtime.dspSampleRate.load(std::memory_order_acquire),
      runtime.bridgeLatency.latencyFrames(), inputRate);
  if (!processLatency.valid) {
    failRuntime(runtime, "cannot represent PipeWire processing latency");
    return false;
  }
  runtime.latencyState.setProcessLatencyFrames(processLatency.frames);
  return publishPipeWireLatencyDirection(
             runtime, SPA_DIRECTION_INPUT, true) &&
         publishPipeWireLatencyDirection(
             runtime, SPA_DIRECTION_OUTPUT, true);
}

static void latencyUpdateRequested(void *data, std::uint64_t) {
  auto &runtime = *static_cast<PipeWireRuntime *>(data);
  static_cast<void>(publishPipeWireLatencies(runtime));
}

static void requestPipeWireLatencyUpdate(
    PipeWireRuntime &runtime) noexcept {
  if (runtime.mainLoop == nullptr || runtime.latencyUpdateSource == nullptr) {
    return;
  }
  const auto result = pw_loop_signal_event(
      pw_main_loop_get_loop(runtime.mainLoop), runtime.latencyUpdateSource);
  if (result < 0) {
    runtime.processingErrors.fetch_add(1, std::memory_order_relaxed);
  }
}

static void refreshPipeWireDspLatency(
    PipeWireRuntime &runtime) noexcept {
  runtime.pipeWireDspLatencyFrames.store(
      runtime.pipeline.activeLatencyFrames(), std::memory_order_release);
  requestPipeWireLatencyUpdate(runtime);
}

static void completeRuntime(PipeWireRuntime &runtime) {
  if (runtime.completed) {
    return;
  }
  runtime.completed = true;
  runtime.preparationGeneration.shutdown();
  completePendingRateRequest(runtime, "PipeTune daemon stopped");
  {
    auto lock = std::scoped_lock(runtime.profileRequestMutex);
    runtime.profileRequestError = "PipeTune daemon stopped";
    if (runtime.profileRequestCompletion) runtime.profileRequestCompletion->try_resolve();
  }
  {
    auto lock = std::scoped_lock(runtime.outputRequestMutex);
    runtime.outputRequestError = "PipeTune daemon stopped";
    runtime.outputRequestCompleted = true;
    runtime.outputRequestsStopped = true;
    if (runtime.outputRequestCompletion) runtime.outputRequestCompletion->try_resolve();
  }
  pw_main_loop_quit(runtime.mainLoop);
}

static bool isReadyState(pw_stream_state state) noexcept {
  return state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING;
}

static bool setInputAlwaysProcess(PipeWireRuntime &runtime, bool enabled) {
  if (runtime.inputAlwaysProcess == enabled || runtime.inputStream == nullptr) {
    return true;
  }
  auto *properties = pw_properties_new(
      PW_KEY_NODE_ALWAYS_PROCESS, enabled ? "true" : "false", nullptr);
  if (properties == nullptr) {
    failRuntime(runtime, "cannot allocate PipeWire scheduling properties");
    return false;
  }
  const auto result =
      pw_stream_update_properties(runtime.inputStream, &properties->dict);
  pw_properties_free(properties);
  if (result < 0) {
    failRuntime(runtime,
                systemError("cannot update PipeWire scheduling", result));
    return false;
  }
  runtime.inputAlwaysProcess = enabled;
  return true;
}

static void finishOutputChange(PipeWireRuntime &runtime);

static bool usesDistribution(const PipeWirePipelineOptions &options) {
  return options.virtualOutput || options.outputConfiguration.mode == OutputMode::multiple;
}

static bool outputVolumeIsReady(const PipeWireRuntime &runtime) {
  if (!runtime.outputVolume) return true;
  const auto multiple = usesDistribution(runtime.options);
  if (!pipeWireOutputVolumeReady(*runtime.outputVolume, multiple)) return false;
  if (!multiple || runtime.options.virtualOutput) return true;
  if (!runtime.masterControlsInitialized) return false;
  const auto resolved = resolveConfiguredOutputs(runtime.options.outputConfiguration, runtime.availableOutputs.outputs);
  for (const auto &output : resolved) {
    if (!output.inventoryIndex) continue;
    const auto serial = runtime.availableOutputs.outputs[*output.inventoryIndex].nodeSerial;
    const auto volume = std::find_if(runtime.availableOutputs.volumes.begin(), runtime.availableOutputs.volumes.end(),
        [&](const auto &item) { return item.nodeSerial == serial; });
    if (volume == runtime.availableOutputs.volumes.end() || !volume->muted || *volume->muted ||
        volume->channelVolumes.empty()) return false;
    for (const auto gain : volume->channelVolumes)
      if (std::abs(gain * volume->volume.value_or(1.0F) - 1.0F) > 0.00001F) return false;
  }
  return true;
}

static void finishReadinessCheck(PipeWireRuntime &runtime) {
  const auto volumeReady = outputVolumeIsReady(runtime);
  runtime.physicalVolumeReady.store(volumeReady, std::memory_order_release);
  if (!volumeReady || runtime.completed || !runtime.error.empty()) return;
  if (!runtime.inputReady || !runtime.outputReady ||
      !runtime.inputFormatReady || !runtime.outputFormatReady ||
      !runtime.inputFormatNegotiated.load(std::memory_order_acquire) ||
      !runtime.rateBridgeReady.load(std::memory_order_acquire)) {
    return;
  }
  const auto inputRate =
      runtime.inputStreamSampleRate.load(std::memory_order_acquire);
  const auto outputRate =
      runtime.outputStreamSampleRate.load(std::memory_order_acquire);
  if (inputRate == 0 || inputRate != outputRate) {
    return;
  }
  if (!setInputAlwaysProcess(runtime, false)) {
    return;
  }
  finishOutputChange(runtime);

  auto completedRateChange = false;
  {
    auto lock = std::scoped_lock(runtime.rateStateMutex);
    if (runtime.rateTransitioning) {
      runtime.rateTransitioning = false;
      completedRateChange = true;
    }
  }
  if (completedRateChange) {
    completePendingRateRequest(runtime, {});
    requestControlStatusUpdate(runtime);
  }

  if (!runtime.readyNotified) {
    runtime.readyNotified = true;
    if (runtime.options.readyCallback != nullptr) {
      runtime.options.readyCallback(runtime.options.readyUserData);
    }
  }
  if (runtime.mode == PipeWireRunMode::untilReady) {
    completeRuntime(runtime);
  }
}

static void streamStateChanged(void *data, pw_stream_state previousState,
                               pw_stream_state state, const char *error) {
  auto &context = *static_cast<StreamCallbackContext *>(data);
  auto &runtime = *context.runtime;
  if (state == PW_STREAM_STATE_ERROR) {
    const auto detail =
        error == nullptr ? std::string("unknown PipeWire stream error")
                         : std::string(error);
    if (context.input) {
      runtime.inputReady = false;
      runtime.inputFormatReady = false;
      runtime.inputFormatNegotiated.store(false, std::memory_order_release);
      failRuntime(runtime, "filter input: " + detail);
    } else {
      runtime.outputReady = false;
      runtime.outputFormatReady = false;
      if (runtime.previousOutput.has_value()) failRuntime(runtime, "filter output: " + detail);
      requestControlStatusUpdate(runtime);
    }
    return;
  }
  if (pipeWireStateTransitionInvalidatesQueuedAudio(previousState, state)) {
    // PipeWire keeps already queued buffers when a graph is suspended. They
    // belong to the previous source activation and must not play on resume.
    auto *stream = context.input ? runtime.inputStream : runtime.outputStream;
    if (stream != nullptr && pw_stream_flush(stream, false) < 0) {
      runtime.processingErrors.fetch_add(1, std::memory_order_relaxed);
    }
    if (context.input) {
      if (runtime.outputStream != nullptr && pw_stream_flush(runtime.outputStream, false) < 0)
        runtime.processingErrors.fetch_add(1, std::memory_order_relaxed);
      resetSourceHistory(runtime);
    } else {
      resetOutputTransition(runtime);
    }
  }
  if (context.input) {
    runtime.inputReady = isReadyState(state);
    runtime.inputFormatNegotiated.store(
        runtime.inputReady && runtime.inputFormatReady,
        std::memory_order_release);
  } else {
    runtime.outputReady = isReadyState(state);
  }
  requestControlStatusUpdate(runtime);
  finishReadinessCheck(runtime);
}

static std::uint32_t streamChannelCount(const PipeWirePipelineOptions &options, bool input) noexcept {
  return input && options.inputChannelCount != 0 ? options.inputChannelCount : options.channelCount;
}

static spa_audio_info_raw makeRawFormat(std::uint32_t channelCount,
                                        std::uint32_t sampleRate, bool numbered) {
  auto info = spa_audio_info_raw{};
  info.format = SPA_AUDIO_FORMAT_F32P;
  info.rate = sampleRate;
  info.channels = channelCount;
  if (numbered) {
    for (auto channel = 0U; channel < channelCount; ++channel) info.position[channel] = SPA_AUDIO_CHANNEL_AUX0 + channel;
    return info;
  }
  switch (channelCount) {
  case 1:
    info.position[0] = SPA_AUDIO_CHANNEL_MONO;
    break;
  case 2:
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;
    break;
  case 3:
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;
    info.position[2] = SPA_AUDIO_CHANNEL_FC;
    break;
  case 4:
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;
    info.position[2] = SPA_AUDIO_CHANNEL_RL;
    info.position[3] = SPA_AUDIO_CHANNEL_RR;
    break;
  case 5:
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;
    info.position[2] = SPA_AUDIO_CHANNEL_FC;
    info.position[3] = SPA_AUDIO_CHANNEL_RL;
    info.position[4] = SPA_AUDIO_CHANNEL_RR;
    break;
  case 6:
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;
    info.position[2] = SPA_AUDIO_CHANNEL_FC;
    info.position[3] = SPA_AUDIO_CHANNEL_LFE;
    info.position[4] = SPA_AUDIO_CHANNEL_RL;
    info.position[5] = SPA_AUDIO_CHANNEL_RR;
    break;
  case 7:
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;
    info.position[2] = SPA_AUDIO_CHANNEL_FC;
    info.position[3] = SPA_AUDIO_CHANNEL_LFE;
    info.position[4] = SPA_AUDIO_CHANNEL_RC;
    info.position[5] = SPA_AUDIO_CHANNEL_SL;
    info.position[6] = SPA_AUDIO_CHANNEL_SR;
    break;
  case 8:
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;
    info.position[2] = SPA_AUDIO_CHANNEL_FC;
    info.position[3] = SPA_AUDIO_CHANNEL_LFE;
    info.position[4] = SPA_AUDIO_CHANNEL_RL;
    info.position[5] = SPA_AUDIO_CHANNEL_RR;
    info.position[6] = SPA_AUDIO_CHANNEL_SL;
    info.position[7] = SPA_AUDIO_CHANNEL_SR;
    break;
  default:
    // Numbered multichannel buses use PipeWire AUX positions to preserve
    // their explicit planar order beyond the standard surround layouts.
    for (auto channel = std::uint32_t{0}; channel < channelCount;
         ++channel) {
      info.position[channel] = SPA_AUDIO_CHANNEL_AUX0 + channel;
    }
    break;
  }
  return info;
}

static spa_pod *buildBufferParameter(spa_pod_builder &builder,
                                     const PipeWirePipelineOptions &options,
                                     std::uint32_t channelCount) {
  auto frame = spa_pod_frame{};
  spa_pod_builder_push_object(&builder, &frame, SPA_TYPE_OBJECT_ParamBuffers,
                              SPA_PARAM_Buffers);
  spa_pod_builder_add(
      &builder, SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(8, 2, 32),
      SPA_PARAM_BUFFERS_blocks,
      SPA_POD_Int(static_cast<int>(channelCount)),
      SPA_PARAM_BUFFERS_size,
      SPA_POD_CHOICE_RANGE_Int(static_cast<int>(options.maxFrames * kSampleBytes),
                               static_cast<int>(32 * kSampleBytes),
                               static_cast<int>(options.maxFrames * kSampleBytes)),
      SPA_PARAM_BUFFERS_stride, SPA_POD_Int(static_cast<int>(kSampleBytes)),
      SPA_PARAM_BUFFERS_dataType,
      SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd) |
                               (1 << SPA_DATA_MemId)),
      0);
  return static_cast<spa_pod *>(spa_pod_builder_pop(&builder, &frame));
}

static spa_pod *buildAutomaticFormatParameter(
    spa_pod_builder &builder, std::uint32_t channelCount,
    std::uint32_t preferredRate, bool numbered) {
  auto info = makeRawFormat(channelCount, preferredRate, numbered);
  auto frame = spa_pod_frame{};
  spa_pod_builder_push_object(&builder, &frame, SPA_TYPE_OBJECT_Format,
                              SPA_PARAM_EnumFormat);
  spa_pod_builder_add(
      &builder, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_audio),
      SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
      SPA_FORMAT_AUDIO_format, SPA_POD_Id(SPA_AUDIO_FORMAT_F32P),
      SPA_FORMAT_AUDIO_rate,
      SPA_POD_CHOICE_RANGE_Int(static_cast<int>(preferredRate),
                               static_cast<int>(kMinimumGraphSampleRate),
                               static_cast<int>(kMaximumGraphSampleRate)),
      SPA_FORMAT_AUDIO_channels,
      SPA_POD_Int(static_cast<int>(channelCount)),
      SPA_FORMAT_AUDIO_position,
      SPA_POD_Array(sizeof(std::uint32_t), SPA_TYPE_Id, info.channels,
                    info.position),
      0);
  return static_cast<spa_pod *>(spa_pod_builder_pop(&builder, &frame));
}

static cardio::promise<PipelineLoadResult> prepareMainLoopReplacementAsync(
    PipeWireRuntime &runtime, PipelineBuildOptions options, const PreparationTicket &ticket,
    cardio::cancellation parent) {
  const auto registration = parent.on_cancellation_requested([source = ticket.source]() mutable { source.cancel(); });
  parent.throw_if_cancellation_requested();
  const auto prepare = [&](cardio::cancellation cancellation) {
    auto guard = std::scoped_lock(runtime.pipelineMutationMutex);
    return runtime.pipeline.rebuildActiveAsync(options, {}, cancellation);
  };
  if (runtime.mode != PipeWireRunMode::untilInterrupted)
    co_return std::move(co_await prepare(ticket.source.get_cancellation()));
  auto interrupted = false;
  try {
    auto result = std::move(co_await withPreparationTermination<PipelineLoadResult>(prepare, ticket.source, interrupted));
    if (interrupted) completeRuntime(runtime);
    co_return result;
  } catch (...) {
    if (interrupted) completeRuntime(runtime);
    throw;
  }
}

// PipeWire's main loop has no cardio dispatcher. Capture the recipe on a
// temporary GIO dispatcher, release the mutation mutex for preparation, and
// restore the caller's lock before validating or publishing the candidate.
static std::string replacePipelineAtRate(PipeWireRuntime &runtime,
    PipelineBuildOptions options, std::unique_lock<std::mutex> &pipelineLock) {
  const auto ticket = runtime.preparationGeneration.begin();
  auto cancellation = cardio::cancellation{};
  {
    auto guard = std::scoped_lock(runtime.rateRequestMutex);
    if (runtime.rateRequestPending) cancellation = runtime.rateRequestCancellation;
  }
  pipelineLock.unlock();
  auto loaded = PipelineLoadResult{};
  try {
    loaded = runPreparation<PipelineLoadResult>([&] {
      return prepareMainLoopReplacementAsync(runtime, options, ticket, cancellation);
    });
  } catch (const std::exception &error) { loaded.error = error.what(); }
  pipelineLock.lock();
  runtime.preparationGeneration.finish(ticket);
  if (!runtime.preparationGeneration.current(ticket))
    return "pipeline preparation was superseded or canceled";
  if (!loaded.pipeline) return loaded.error;

  // A rate-dependent effect can be the only user of a higher stereo pair.
  // Keep the device layout, but replace both converters and the internal ring
  // between callbacks when the inferred DSP layout changes.
  const auto resize = options.inferChannelsFromPreset &&
      (loaded.pipeline->maxChannels() != runtime.audioBuffers->channels ||
       loaded.pipeline->outputChannelCount() != runtime.audioBuffers->outputChannels);
  if (resize) {
    auto buffers = std::unique_ptr<PipeWireAudioBuffers>{};
    try {
      buffers = std::make_unique<PipeWireAudioBuffers>(loaded.pipeline->maxChannels(),
          loaded.pipeline->outputChannelCount(), runtime.options.ringCapacityFrames, options.maxFrames);
    } catch (const std::exception &error) { return error.what(); }
    if (runtime.inputStream && pw_stream_set_active(runtime.inputStream, false) < 0)
      return "cannot pause PipeWire input for a new DSP layout";
    if (runtime.outputStream && pw_stream_set_active(runtime.outputStream, false) < 0) {
      if (runtime.inputStream) static_cast<void>(pw_stream_set_active(runtime.inputStream, true));
      return "cannot pause PipeWire output for a new DSP layout";
    }
    runtime.rateBridgeReady.store(false, std::memory_order_release);
    runtime.retiredOverrunFrames += runtime.audioBuffers->ring.overrunFrames();
    runtime.retiredUnderrunFrames += runtime.audioBuffers->ring.underrunFrames();
    runtime.audioBuffers = std::move(buffers);
    clearOutputPeaks(runtime.outputPeakTelemetry);
  }
  runtime.pipeline.replace(std::move(loaded.pipeline));
  if (resize) {
    for (auto *stream : {runtime.outputStream, runtime.inputStream})
      if (stream && pw_stream_set_active(stream, true) < 0)
        failRuntime(runtime, "cannot resume PipeWire after a DSP layout change");
  }
  return {};
}

static bool applyNegotiatedStreamRate(PipeWireRuntime &runtime, bool input,
                                      std::uint32_t negotiatedRate) {
  if (negotiatedRate < kMinimumGraphSampleRate ||
      negotiatedRate > kMaximumGraphSampleRate) {
    failRuntime(runtime, "PipeWire negotiated an unsupported stream rate");
    return false;
  }
  auto policy = SampleRatePolicy{};
  auto retainInputRate = false;
  {
    auto lock = std::scoped_lock(runtime.rateStateMutex);
    policy = runtime.configuredRatePolicy;
    retainInputRate = !input && !runtime.rateError.empty();
  }
  auto bridgeRates =
      resolveSampleRateBridgeRates(policy, negotiatedRate);
  if (bridgeRates.streamSampleRate == 0 || bridgeRates.dspSampleRate == 0) {
    failRuntime(runtime, "cannot resolve PipeWire and DSP sample rates");
    return false;
  }
  const auto otherStreamRate =
      input ? runtime.outputStreamSampleRate.load(std::memory_order_acquire)
            : runtime.inputStreamSampleRate.load(std::memory_order_acquire);
  if (otherStreamRate != 0 && otherStreamRate != negotiatedRate) {
    failRuntime(runtime,
                "PipeWire negotiated different rates for the filter nodes");
    return false;
  }
  const auto currentRate =
      runtime.dspSampleRate.load(std::memory_order_acquire);
  if (retainInputRate && runtime.rateBridgeDspRate == currentRate &&
      runtime.rateBridgeStreamRate == bridgeRates.streamSampleRate)
    bridgeRates.dspSampleRate = currentRate;
  if (currentRate != bridgeRates.dspSampleRate) {
    auto pipelineLock =
        std::unique_lock<std::mutex>(runtime.pipelineMutationMutex);
    {
      auto lock = std::scoped_lock(runtime.rateStateMutex);
      runtime.rateTransitioning = true;
    }
    const auto error = replacePipelineAtRate(runtime,
        {.sampleRate = static_cast<float>(bridgeRates.dspSampleRate),
         .maxChannels = runtime.options.channelCount,
         .maxFrames = runtime.options.maxFrames,
         .inferChannelsFromPreset = runtime.options.inferChannelsFromPreset}, pipelineLock);
    if (!error.empty()) {
      if (runtime.completed) return false;
      {
        auto lock = std::scoped_lock(runtime.rateStateMutex);
        runtime.rateError = error;
      }
      completePendingRateRequest(runtime, error);
      // A negotiated graph rate can still be bridged to the retained DSP rate.
      // An unavailable source must not destroy the working pipeline.
      bridgeRates.dspSampleRate = currentRate;
    } else {
      runtime.pipeWireDspLatencyFrames.store(
          runtime.pipeline.activeLatencyFrames(), std::memory_order_release);
      runtime.dspIdleState.replaceActivity(
          runtime.processingMode == ProcessingMode::preset
              ? DspActivity::active
              : DspActivity::bypassed);
      runtime.dspSampleRate.store(bridgeRates.dspSampleRate,
                                  std::memory_order_release);
      runtime.processedInputFrames = 0;
    }
  }
  if (input) {
    runtime.inputStreamSampleRate.store(negotiatedRate,
                                        std::memory_order_release);
  } else {
    runtime.outputStreamSampleRate.store(negotiatedRate,
                                         std::memory_order_release);
  }
  if (input) {
    runtime.rateBridgeReady.store(false, std::memory_order_release);
    const auto inputError = runtime.audioBuffers->inputRateConverter.configure(
        bridgeRates.streamSampleRate, bridgeRates.dspSampleRate);
    const auto outputError = runtime.audioBuffers->outputRateConverter.configure(
        bridgeRates.dspSampleRate, bridgeRates.streamSampleRate);
    const auto measuredDelay = measureSampleRateBridgeDelay(
        bridgeRates.streamSampleRate, bridgeRates.dspSampleRate);
    if (inputError != 0 || outputError != 0 || measuredDelay.error != 0) {
      failRuntime(runtime,
                  "cannot configure PipeWire-to-DSP sample-rate conversion");
      return false;
    }
    const auto bridgeChanged =
        runtime.rateBridgeStreamRate != 0 &&
        (runtime.rateBridgeStreamRate != bridgeRates.streamSampleRate ||
         runtime.rateBridgeDspRate != bridgeRates.dspSampleRate);
    if (bridgeChanged || runtime.silenceNextRateBridge) {
      startOutputTransition(runtime);
    }
    runtime.rateBridgeStreamRate = bridgeRates.streamSampleRate;
    runtime.rateBridgeDspRate = bridgeRates.dspSampleRate;
    runtime.bridgeLatency.configure(measuredDelay.delayFrames);
    runtime.silenceNextRateBridge = false;
    runtime.rateBridgeReady.store(true, std::memory_order_release);
  } else if (runtime.rateBridgeStreamRate == bridgeRates.streamSampleRate &&
             runtime.rateBridgeDspRate == bridgeRates.dspSampleRate) {
    runtime.rateBridgeReady.store(true, std::memory_order_release);
  }
  return true;
}

static bool publishInputVolume(PipeWireRuntime &runtime, pw_stream *stream, std::uint32_t channels) {
  auto storage = std::array<std::uint8_t, 512>{};
  auto builder = SPA_POD_BUILDER_INIT(storage.data(), storage.size());
  auto volumes = std::array<float, 16>{}, unity = std::array<float, 16>{};
  std::fill_n(volumes.begin(), channels, runtime.masterVolume);
  std::fill_n(unity.begin(), channels, 1.0F);
  const auto *properties = static_cast<const spa_pod *>(spa_pod_builder_add_object(
      &builder, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props,
      SPA_PROP_volume, SPA_POD_Float(1.0F),
      SPA_PROP_mute, SPA_POD_Bool(runtime.masterMute),
      SPA_PROP_channelVolumes, SPA_POD_Array(sizeof(float), SPA_TYPE_Float, channels, volumes.data()),
      SPA_PROP_softMute, SPA_POD_Bool(false),
      SPA_PROP_softVolumes, SPA_POD_Array(sizeof(float), SPA_TYPE_Float, channels, unity.data())));
  runtime.publishingMasterVolume = true;
  const auto result = pw_stream_set_param(stream, SPA_PARAM_Props, properties);
  runtime.publishingMasterVolume = false;
  return result >= 0;
}

static bool publishMasterVolume(PipeWireRuntime &runtime) {
  // Public sinks report one master state but always feed unattenuated PCM.
  // The mixed bus starts muted, including after recreation, until restoration.
  if (runtime.inputStream && !publishInputVolume(runtime, runtime.inputStream, 2)) return false;
  if (runtime.directOutput && !publishInputVolume(runtime, pipeWireDirectInput(*runtime.directOutput), runtime.options.channelCount)) return false;
  return !runtime.outputVolume || setPipeWireOutputVolume(*runtime.outputVolume, runtime.options.channelCount,
      runtime.masterVolume, !runtime.masterControlsInitialized || runtime.masterMute);
}

static void updateMasterVolume(PipeWireRuntime &runtime, const spa_pod *parameter) {
  if (parameter == nullptr || runtime.publishingMasterVolume || pw_stream_get_node_id(runtime.inputStream) == PW_ID_ANY) return;
  auto volume = 1.0F;
  if (const auto *property = spa_pod_find_prop(parameter, nullptr, SPA_PROP_volume)) spa_pod_get_float(&property->value, &volume);
  if (!std::isfinite(volume) || volume < 0) return;
  auto muted = runtime.masterMute;
  auto gain = runtime.masterVolume;
  if (const auto *property = spa_pod_find_prop(parameter, nullptr, SPA_PROP_mute)) spa_pod_get_bool(&property->value, &muted);
  if (const auto *property = spa_pod_find_prop(parameter, nullptr, SPA_PROP_channelVolumes)) {
    auto channels = std::array<float, 16>{};
    const auto count = spa_pod_copy_array(&property->value, SPA_TYPE_Float, channels.data(), channels.size());
    if (count != 0 && std::all_of(channels.begin(), channels.begin() + count, [](float gain) { return std::isfinite(gain) && gain >= 0; })) {
      // Both public inputs expose one master gain. Normalize any balance
      // request to the louder channel instead of inventing per-device balance.
      gain = *std::max_element(channels.begin(), channels.begin() + count);
    } else return;
  }
  gain *= volume;
  if (!std::isfinite(gain)) return;
  runtime.masterVolume = gain;
  runtime.masterMute = muted;
  const auto initializing = !runtime.masterControlsInitialized;
  runtime.masterControlsInitialized = true;
  if (!publishMasterVolume(runtime)) return failRuntime(runtime, "cannot publish multiple-output master volume");
  if (initializing) {
    // Mark initialization after publishing normalized controls, so a policy
    // restart preserves this daemon's current values.
    const auto property = spa_dict_item{"node.pipetune.master-state", "retained"};
    const auto properties = spa_dict{0, 1, &property};
    if (pw_stream_update_properties(runtime.inputStream, &properties) < 0)
      return failRuntime(runtime, "cannot acknowledge master control initialization");
  }
  finishReadinessCheck(runtime);
}

static void streamParameterChanged(void *data, std::uint32_t id,
                                   const spa_pod *parameter) {
  auto &context = *static_cast<StreamCallbackContext *>(data);
  auto &runtime = *context.runtime;
  if (id == SPA_PARAM_Props && context.input && usesDistribution(runtime.options)) {
    updateMasterVolume(runtime, parameter);
    return;
  }
  if (id == SPA_PARAM_Latency) {
    const auto update = runtime.latencyState.updatePortLatency(parameter);
    if (update.valid) {
      static_cast<void>(publishPipeWireLatencyDirection(
          runtime, update.direction, false));
    }
    return;
  }
  if (id == SPA_PARAM_ProcessLatency) {
    // PipeTune owns this value. A differing server-side reset is answered on
    // the main loop with the latest DSP and bridge latency.
    if (!runtime.latencyState.processLatencyMatches(parameter)) {
      requestPipeWireLatencyUpdate(runtime);
    }
    return;
  }
  if (id != SPA_PARAM_Format) {
    return;
  }
  if (parameter == nullptr) {
    if (context.input) {
      resetSourceHistory(runtime);
    } else {
      resetOutputTransition(runtime);
    }
    runtime.silenceNextRateBridge = true;
    runtime.rateBridgeReady.store(false, std::memory_order_release);
    if (context.input) {
      runtime.inputFormatReady = false;
      runtime.inputStreamSampleRate.store(0, std::memory_order_release);
      runtime.inputFormatNegotiated.store(false,
                                          std::memory_order_release);
    } else {
      runtime.outputFormatReady = false;
      runtime.outputStreamSampleRate.store(0, std::memory_order_release);
    }
    runtime.graphSampleRate.store(0, std::memory_order_release);
    requestControlStatusUpdate(runtime);
    return;
  }
  auto negotiated = spa_audio_info_raw{};
  const auto parseResult = spa_format_audio_raw_parse(parameter, &negotiated);
  const auto previousRate =
      runtime.dspSampleRate.load(std::memory_order_acquire);
  if (parseResult < 0 || negotiated.format != SPA_AUDIO_FORMAT_F32P ||
      negotiated.channels != streamChannelCount(runtime.options, context.input) ||
      !applyNegotiatedStreamRate(runtime, context.input, negotiated.rate)) {
    if (!runtime.error.empty()) {
      return;
    }
    failRuntime(runtime, "PipeWire negotiated an unsupported audio format");
    return;
  }
  const auto currentRate =
      runtime.dspSampleRate.load(std::memory_order_acquire);
  if (previousRate != currentRate) {
    if (context.input) {
      runtime.outputFormatReady = false;
      runtime.outputStreamSampleRate.store(0, std::memory_order_release);
    } else {
      runtime.inputFormatReady = false;
      runtime.inputStreamSampleRate.store(0, std::memory_order_release);
      runtime.inputFormatNegotiated.store(false,
                                          std::memory_order_release);
    }
  }

  auto storage = std::array<std::uint8_t, 512>{};
  auto builder = spa_pod_builder{};
  spa_pod_builder_init(&builder, storage.data(), storage.size());
  const spa_pod *parameters[] = {
      buildBufferParameter(builder, runtime.options, streamChannelCount(runtime.options, context.input))};
  auto *stream = context.input ? runtime.inputStream : runtime.outputStream;
  const auto updateResult = pw_stream_update_params(stream, parameters, 1);
  if (updateResult < 0) {
    failRuntime(runtime,
                systemError("cannot configure PipeWire buffers", updateResult));
    return;
  }
  if (context.input) {
    runtime.inputFormatReady = true;
    runtime.inputFormatNegotiated.store(runtime.inputReady,
                                        std::memory_order_release);
  } else {
    runtime.outputFormatReady = true;
  }
  if (!publishPipeWireLatencies(runtime)) {
    return;
  }
  requestControlStatusUpdate(runtime);
  finishReadinessCheck(runtime);
}

static void updateGraphSampleRate(PipeWireRuntime &runtime,
                                  pw_stream *stream) noexcept {
  auto time = pw_time{};
  if (pw_stream_get_time_n(stream, &time, sizeof(time)) < 0) {
    return;
  }
  const auto sampleRate = pipeWireGraphSampleRate(time.rate);
  if (sampleRate >= kMinimumGraphSampleRate &&
      sampleRate <= kMaximumGraphSampleRate) {
    runtime.graphSampleRate.store(sampleRate, std::memory_order_release);
  }
}

static bool convertProcessedDspFrames(
    PipeWireRuntime &runtime, std::span<const float> dspSamples,
    std::uint32_t dspFrameCount, std::uint64_t generation) noexcept {
  auto dspFrameOffset = std::uint32_t{0};
  while (dspFrameOffset < dspFrameCount) {
    auto convertedScratch = std::span<float>(runtime.audioBuffers->convertedScratch);
    const auto converted = runtime.audioBuffers->outputRateConverter.process(
        dspSamples, dspFrameCount, dspFrameOffset,
        dspFrameCount - dspFrameOffset, convertedScratch,
        runtime.options.maxFrames);
    if (converted.error != 0 ||
        (converted.inputFramesUsed == 0 &&
         converted.outputFramesGenerated == 0)) {
      return false;
    }
    dspFrameOffset += converted.inputFramesUsed;
    if (converted.outputFramesGenerated == 0) {
      continue;
    }
    convertedScratch = convertedScratch.first(
        static_cast<std::size_t>(runtime.audioBuffers->channels) *
        converted.outputFramesGenerated);
    runtime.audioBuffers->ring.write(convertedScratch,
                       converted.outputFramesGenerated, generation);
  }
  return true;
}

static bool processStreamInputBlock(PipeWireRuntime &runtime,
                                    std::span<const float> streamSamples,
                                    std::uint32_t streamFrameCount) noexcept {
  auto inputFrameOffset = std::uint32_t{0};
  while (inputFrameOffset < streamFrameCount) {
    auto dspScratch = std::span<float>(runtime.audioBuffers->dspScratch);
    const auto converted = runtime.audioBuffers->inputRateConverter.process(
        streamSamples, streamFrameCount, inputFrameOffset,
        streamFrameCount - inputFrameOffset, dspScratch,
        runtime.options.maxFrames);
    if (converted.error != 0 ||
        (converted.inputFramesUsed == 0 &&
         converted.outputFramesGenerated == 0)) {
      return false;
    }
    inputFrameOffset += converted.inputFramesUsed;
    const auto dspFrameCount = converted.outputFramesGenerated;
    if (dspFrameCount == 0) {
      continue;
    }
    dspScratch = dspScratch.first(
        static_cast<std::size_t>(runtime.audioBuffers->channels) *
        dspFrameCount);
    const auto sampleRate =
        runtime.dspSampleRate.load(std::memory_order_relaxed);
    const auto timeSeconds =
        static_cast<double>(runtime.processedInputFrames) / sampleRate;
    const auto idleState = runtime.dspIdleState.load();
    const auto processed = runtime.pipeline.processWithIdle(
        dspScratch, runtime.audioBuffers->channels, dspFrameCount,
        timeSeconds, idleState.policy);
    static_cast<void>(runtime.dspIdleState.tryReplaceActivity(
        idleState, processed.activity));
    if (processed.status != ProcessStatus::ok) {
      runtime.processingErrors.fetch_add(1, std::memory_order_relaxed);
    }
    runtime.processedInputFrames += dspFrameCount;
    if (!convertProcessedDspFrames(runtime, dspScratch, dspFrameCount,
                                   processed.generation)) {
      return false;
    }
  }
  return true;
}

static void processAvailableInput(PipeWireRuntime &runtime) {
  updateGraphSampleRate(runtime, runtime.inputStream);
  while (true) {
    auto *pipeWireBuffer =
        pw_stream_dequeue_buffer(runtime.inputStream);
    if (pipeWireBuffer == nullptr) {
      return;
    }
    if (pipeWireBuffer->buffer == nullptr) {
      runtime.processingErrors.fetch_add(1, std::memory_order_relaxed);
      pipeWireBuffer->size = 0;
      pw_stream_queue_buffer(runtime.inputStream, pipeWireBuffer);
      continue;
    }
    auto &buffer = *pipeWireBuffer->buffer;
    auto frameCount = std::uint32_t{0};
    const auto inputChannels = streamChannelCount(runtime.options, true);
    if (!inspectPipeWireCaptureBuffer(buffer, inputChannels,
                                      frameCount)) {
      runtime.processingErrors.fetch_add(1, std::memory_order_relaxed);
      pipeWireBuffer->size = 0;
      retirePipeWireCaptureBuffer(buffer);
      pw_stream_queue_buffer(runtime.inputStream, pipeWireBuffer);
      continue;
    }
    if (frameCount != 0) {
      recordInputFrames(runtime.inputTelemetry, frameCount,
                        currentMonotonicNanoseconds());
    }

    if (runtime.rateBridgeReady.load(std::memory_order_acquire)) {
      auto sourceFrame = std::uint32_t{0};
      while (sourceFrame < frameCount) {
        const auto blockFrames =
            std::min(runtime.options.maxFrames, frameCount - sourceFrame);
        auto scratch = std::span<float>(runtime.audioBuffers->inputScratch)
                           .first(static_cast<std::size_t>(
                                      runtime.audioBuffers->channels) *
                                  blockFrames);
        if (!copyPipeWireCaptureBlock(buffer, inputChannels, sourceFrame, blockFrames,
                                     runtime.audioBuffers->channels, scratch) ||
            !processStreamInputBlock(runtime, scratch, blockFrames)) {
          runtime.processingErrors.fetch_add(1,
                                             std::memory_order_relaxed);
        }
        sourceFrame += blockFrames;
      }
    }

    pipeWireBuffer->size = frameCount;
    retirePipeWireCaptureBuffer(buffer);
    pw_stream_queue_buffer(runtime.inputStream, pipeWireBuffer);
  }
}

static void discardAvailableInput(PipeWireRuntime &runtime) noexcept {
  while (true) {
    auto *pipeWireBuffer =
        pw_stream_dequeue_buffer(runtime.inputStream);
    if (pipeWireBuffer == nullptr) {
      return;
    }
    if (pipeWireBuffer->buffer != nullptr) {
      retirePipeWireCaptureBuffer(*pipeWireBuffer->buffer);
    }
    pipeWireBuffer->size = 0;
    pw_stream_queue_buffer(runtime.inputStream, pipeWireBuffer);
  }
}

static void inputProcess(void *data) {
  auto &runtime =
      *static_cast<StreamCallbackContext *>(data)->runtime;
  if (runtime.outputStream != nullptr &&
      pw_stream_trigger_process(runtime.outputStream) >= 0) {
    return;
  }
  discardAvailableInput(runtime);
}

static bool inspectOutputBuffer(const spa_buffer &buffer,
                                std::uint32_t channelCount,
                                std::uint32_t &capacityFrames) noexcept {
  if (buffer.n_datas < channelCount || buffer.datas == nullptr) {
    return false;
  }
  capacityFrames = UINT32_MAX;
  for (auto channel = std::uint32_t{0}; channel < channelCount; ++channel) {
    const auto &plane = buffer.datas[channel];
    if (plane.data == nullptr || plane.chunk == nullptr ||
        plane.maxsize < kSampleBytes) {
      return false;
    }
    capacityFrames = std::min(capacityFrames,
                              plane.maxsize / kSampleBytes);
  }
  return capacityFrames != UINT32_MAX;
}

static void clearOutputChunks(spa_buffer &buffer,
                              std::uint32_t channelCount) noexcept {
  const auto availableChannels = std::min(buffer.n_datas, channelCount);
  for (auto channel = std::uint32_t{0}; channel < availableChannels;
       ++channel) {
    auto &plane = buffer.datas[channel];
    if (plane.chunk != nullptr) {
      plane.chunk->offset = 0;
      plane.chunk->size = 0;
      plane.chunk->stride = static_cast<std::int32_t>(kSampleBytes);
      plane.chunk->flags = SPA_CHUNK_FLAG_EMPTY;
    }
  }
}

static void outputProcess(void *data) {
  auto &runtime =
      *static_cast<StreamCallbackContext *>(data)->runtime;
  const auto historyReady = applyPendingAudioTransition(runtime);
  if (historyReady) processAvailableInput(runtime);
  else discardAvailableInput(runtime);
  updateGraphSampleRate(runtime, runtime.outputStream);
  auto *pipeWireBuffer = pw_stream_dequeue_buffer(runtime.outputStream);
  if (pipeWireBuffer == nullptr || pipeWireBuffer->buffer == nullptr) {
    return;
  }
  auto &buffer = *pipeWireBuffer->buffer;
  auto capacityFrames = std::uint32_t{0};
  if (!inspectOutputBuffer(buffer, runtime.options.channelCount,
                           capacityFrames)) {
    runtime.processingErrors.fetch_add(1, std::memory_order_relaxed);
    clearOutputChunks(buffer, runtime.options.channelCount);
    pipeWireBuffer->size = 0;
    pw_stream_queue_buffer(runtime.outputStream, pipeWireBuffer);
    return;
  }

  const auto suggestedFrames =
      pipeWireBuffer->requested == 0
          ? capacityFrames
          : static_cast<std::uint32_t>(std::min<std::uint64_t>(
                pipeWireBuffer->requested, capacityFrames));
  auto outputFrame = std::uint32_t{0};
  while (outputFrame < suggestedFrames) {
    const auto blockFrames =
        std::min(runtime.options.maxFrames, suggestedFrames - outputFrame);
    auto scratch = std::span<float>(runtime.audioBuffers->outputScratch)
                       .first(static_cast<std::size_t>(
                                  runtime.audioBuffers->channels) *
                              blockFrames);
    const auto pipelineGeneration = runtime.pipeline.activeGeneration();
    const auto silencePrefixFrames =
        historyReady && runtime.rateBridgeReady.load(std::memory_order_acquire)
            ? runtime.bridgeLatency.consumePrefixFrames(blockFrames)
            : blockFrames;
    const auto audioRead = runtime.audioBuffers->ring.readWithSilencePrefix(
        scratch, blockFrames, pipelineGeneration, silencePrefixFrames);
    const auto outputSampleRate = runtime.outputStreamSampleRate.load(
        std::memory_order_relaxed);
    runtime.outputTransitionSilencer.apply(
        scratch, runtime.audioBuffers->channels, blockFrames,
        audioRead.availableFrames, pipelineGeneration,
        pipelineTransitionSilenceFrames(outputSampleRate),
        pipelineTransitionFadeFrames(outputSampleRate));
    for (auto channel = std::uint32_t{0};
         channel < runtime.audioBuffers->channels; ++channel) {
      auto source = scratch.subspan(
          static_cast<std::size_t>(channel) * blockFrames, blockFrames);
      if (channel < runtime.audioBuffers->outputChannels)
        recordOutputPeak(runtime.outputPeakTelemetry, channel, source);
    }
    // The preset can generate more or fewer channels than the device routing.
    // Measure its complete PCM before discarding unassigned outputs, and keep
    // physical channels beyond the prepared DSP width explicitly silent.
    for (auto channel = std::uint32_t{0}; channel < runtime.options.channelCount; ++channel) {
      auto *destination = static_cast<float *>(buffer.datas[channel].data) + outputFrame;
      if (runtime.physicalVolumeReady.load(std::memory_order_acquire) && channel < runtime.audioBuffers->channels)
        std::copy_n(scratch.data() + static_cast<std::size_t>(channel) * blockFrames, blockFrames, destination);
      else std::fill_n(destination, blockFrames, 0.0F);
    }
    outputFrame += blockFrames;
  }

  for (auto channel = std::uint32_t{0};
       channel < runtime.options.channelCount; ++channel) {
    auto &chunk = *buffer.datas[channel].chunk;
    chunk.offset = 0;
    chunk.size = suggestedFrames * kSampleBytes;
    chunk.stride = static_cast<std::int32_t>(kSampleBytes);
    chunk.flags = suggestedFrames == 0 ? SPA_CHUNK_FLAG_EMPTY
                                       : SPA_CHUNK_FLAG_NONE;
  }
  pipeWireBuffer->size = suggestedFrames;
  pw_stream_queue_buffer(runtime.outputStream, pipeWireBuffer);
}

static pw_properties *makePipeWireProperties(
    const FilterNodeProperties &properties) {
  auto *result = pw_properties_new(nullptr, nullptr);
  if (result == nullptr) {
    return nullptr;
  }
  for (const auto &[key, value] : properties) {
    if (pw_properties_set(result, key.c_str(), value.c_str()) < 0) {
      pw_properties_free(result);
      return nullptr;
    }
  }
  return result;
}

static FilterGraphProperties currentFilterGraphProperties(
    PipeWireRuntime &runtime) {
  auto fixedSampleRate = std::optional<std::uint32_t>{};
  auto forceRate = false;
  {
    auto lock = std::scoped_lock(runtime.rateStateMutex);
    if (runtime.configuredRatePolicy.mode == SampleRateMode::fixed) {
      fixedSampleRate = runtime.configuredRatePolicy.fixedRate;
      forceRate = runtime.configuredRatePolicy.enforcement ==
                  SampleRateEnforcement::force;
    }
  }
  auto graph = makeFilterGraphProperties(
      {.nodeName = runtime.options.filterName,
       .nodeDescription = runtime.options.outputConfiguration.mode == OutputMode::multiple
           ? "PipeTune Processed Audio" : runtime.singleOutputDescription,
       .fixedSampleRate = fixedSampleRate,
       .channelCount = runtime.options.channelCount,
       .forceRate = forceRate,
       .inputChannelCount = streamChannelCount(runtime.options, true),
       .multipleOutputs = runtime.options.outputConfiguration.mode == OutputMode::multiple,
       .virtualOutput = runtime.options.virtualOutput,
       .distributionSerial = runtime.options.virtualOutput && runtime.outputVolume
           ? pipeWireDistributionSerial(*runtime.outputVolume) : 0});
  if (!runtime.options.virtualOutput && runtime.options.outputConfiguration.mode == OutputMode::multiple)
    graph.input.emplace_back("node.pipetune.master-state", runtime.masterControlsInitialized ? "retained" : "restore");
  return graph;
}

static std::string connectStream(PipeWireRuntime &runtime, pw_stream *stream,
                                 pw_direction direction, bool autoconnect,
                                 bool reconnect) {
  auto storage = std::array<std::uint8_t, 1024>{};
  auto builder = spa_pod_builder{};
  spa_pod_builder_init(&builder, storage.data(), storage.size());
  const auto preferredRate =
      runtime.dspSampleRate.load(std::memory_order_acquire);
  auto policy = SampleRatePolicy{};
  {
    auto lock = std::scoped_lock(runtime.rateStateMutex);
    policy = runtime.configuredRatePolicy;
  }
  const auto channelCount = streamChannelCount(runtime.options, direction == PW_DIRECTION_INPUT);
  const auto numbered = direction == PW_DIRECTION_OUTPUT && usesDistribution(runtime.options);
  auto info = makeRawFormat(channelCount, preferredRate, numbered);
  const spa_pod *format =
      policy.mode == SampleRateMode::fixed
          ? spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)
          : buildAutomaticFormatParameter(builder, channelCount,
                                          preferredRate, numbered);
  const spa_pod *parameters[] = {format};
  const auto flags =
      makePipeWireStreamFlags(direction, autoconnect, reconnect);
  const auto result =
      pw_stream_connect(stream, direction, PW_ID_ANY,
                        static_cast<pw_stream_flags>(flags), parameters, 1);
  return result < 0 ? systemError("cannot connect PipeWire stream", result)
                    : std::string{};
}

static void destroyOutputStream(PipeWireRuntime &runtime) {
  // Deactivation synchronizes with the stream's data loop. Keeping the node
  // registered preserves application links while its callback is quiescent.
  if (runtime.inputStream != nullptr)
    static_cast<void>(pw_stream_set_active(runtime.inputStream, false));
  if (runtime.outputStream != nullptr) {
    if (runtime.outputListenerInstalled) {
      spa_hook_remove(&runtime.outputListener);
      runtime.outputListenerInstalled = false;
    }
    pw_stream_destroy(runtime.outputStream);
    runtime.outputStream = nullptr;
  }
  // The old data-loop callback is quiescent before a new channel layout or
  // routing configuration can reuse its logical channel numbers.
  clearOutputPeaks(runtime.outputPeakTelemetry);
  resetOutputTransition(runtime);
  runtime.rateBridgeReady.store(false, std::memory_order_release);
  runtime.outputReady = false;
  runtime.outputFormatReady = false;
  runtime.outputStreamSampleRate.store(0, std::memory_order_release);
}

static void destroyAudioStreams(PipeWireRuntime &runtime, bool keepInput = false) {
  if (runtime.outputVolume) runtime.physicalVolumeReady.store(false, std::memory_order_release);
  // Output configuration can replace the slot count. Quiesce the monitor
  // before publishing that width, independently of the direct audio route.
  if (runtime.mixedOutputStream != nullptr)
    static_cast<void>(pw_stream_set_active(runtime.mixedOutputStream, false));
  destroyOutputStream(runtime);
  // Device assignments change the output width. The public Processed input
  // stays stereo, so existing desktop playback can keep its links throughout.
  if (keepInput) return;
  if (runtime.inputStream != nullptr) {
    if (runtime.inputListenerInstalled) {
      spa_hook_remove(&runtime.inputListener);
      runtime.inputListenerInstalled = false;
    }
    pw_stream_destroy(runtime.inputStream);
    runtime.inputStream = nullptr;
  }
  runtime.inputReady = false;
  runtime.outputReady = false;
  runtime.inputFormatReady = false;
  runtime.outputFormatReady = false;
  runtime.inputStreamSampleRate.store(0, std::memory_order_release);
  runtime.outputStreamSampleRate.store(0, std::memory_order_release);
  runtime.graphSampleRate.store(0, std::memory_order_release);
  runtime.latencyState = PipeWireLatencyState{};
  runtime.inputAlwaysProcess = true;
  runtime.inputFormatNegotiated.store(false, std::memory_order_release);
}

static std::string createOutputStream(PipeWireRuntime &runtime,
                                       const FilterGraphProperties &graph) {
  auto *outputProperties = makePipeWireProperties(graph.output);
  if (outputProperties == nullptr) {
    destroyOutputStream(runtime);
    return "cannot allocate PipeWire filter-output properties";
  }
  runtime.outputStream =
      pw_stream_new(runtime.core, "PipeTune filter output", outputProperties);
  if (runtime.outputStream == nullptr) {
    destroyOutputStream(runtime);
    return systemError("cannot create PipeWire filter output", -errno);
  }
  runtime.outputListener = {};
  pw_stream_add_listener(runtime.outputStream, &runtime.outputListener,
                         &runtime.outputEvents, &runtime.outputContext);
  runtime.outputListenerInstalled = true;
  const auto outputError =
      connectStream(runtime, runtime.outputStream, PW_DIRECTION_OUTPUT,
                    graph.outputAutoconnect, graph.outputReconnect);
  if (!outputError.empty()) {
    destroyOutputStream(runtime);
    return outputError;
  }
  return {};
}

static void destroyMixedOutputMeter(PipeWireRuntime &runtime) {
  if (runtime.mixedOutputStream != nullptr) {
    spa_hook_remove(&runtime.mixedOutputListener);
    pw_stream_destroy(runtime.mixedOutputStream);
    runtime.mixedOutputStream = nullptr;
  }
  clearOutputPeaks(runtime.mixedOutputPeakTelemetry);
}

static std::string createMixedOutputMeter(PipeWireRuntime &runtime) {
  const auto target = runtime.options.virtualOutput ? std::to_string(pipeWireDistributionSerial(*runtime.outputVolume))
      : runtime.options.filterName + ".distribution";
  runtime.mixedOutputStream = pw_stream_new(runtime.core, "PipeTune mixed output meter",
      pw_properties_new(PW_KEY_NODE_NAME, (runtime.options.filterName + ".mixed-meter").c_str(),
          PW_KEY_TARGET_OBJECT, target.c_str(), PW_KEY_NODE_DONT_RECONNECT, runtime.options.virtualOutput ? "true" : "false",
          PW_KEY_STREAM_CAPTURE_SINK, "true", PW_KEY_STREAM_MONITOR, "true", "stream.dont-remix", "true",
          "node.passive", "true", "node.dont-fallback", "true", "node.dont-move", "true", "node.linger", "true",
          "node.pipetune.internal", "true", nullptr));
  if (!runtime.mixedOutputStream) return systemError("cannot create mixed output meter", -errno);
  static const auto events = [] {
    auto value = pw_stream_events{};
    value.version = PW_VERSION_STREAM_EVENTS;
    value.process = [](void *data) {
      auto &runtime = *static_cast<PipeWireRuntime *>(data);
      updateGraphSampleRate(runtime, runtime.mixedOutputStream);
      auto *queued = pw_stream_dequeue_buffer(runtime.mixedOutputStream);
      if (!queued) return;
      auto frames = std::uint32_t{0};
      if (queued->buffer && inspectPipeWireCaptureBuffer(*queued->buffer, runtime.options.channelCount, frames)) {
        for (auto channel = 0U; channel < runtime.options.channelCount; ++channel) {
          const auto &plane = queued->buffer->datas[channel];
          if ((plane.chunk->flags & SPA_CHUNK_FLAG_EMPTY) == 0 &&
              plane.chunk->offset <= plane.maxsize && plane.chunk->size <= plane.maxsize - plane.chunk->offset) {
            const auto *samples = reinterpret_cast<const float *>(
                static_cast<const char *>(plane.data) + plane.chunk->offset);
            recordOutputPeak(runtime.mixedOutputPeakTelemetry, channel, {samples, frames});
          }
        }
        retirePipeWireCaptureBuffer(*queued->buffer);
      }
      queued->size = frames;
      pw_stream_queue_buffer(runtime.mixedOutputStream, queued);
    };
    return value;
  }();
  runtime.mixedOutputListener = {};
  pw_stream_add_listener(runtime.mixedOutputStream, &runtime.mixedOutputListener, &events, &runtime);
  auto storage = std::array<std::uint8_t, 1024>{};
  auto builder = SPA_POD_BUILDER_INIT(storage.data(), storage.size());
  const spa_pod *parameters[] = {buildAutomaticFormatParameter(builder, runtime.options.channelCount,
      runtime.dspSampleRate.load(std::memory_order_acquire), true)};
  const auto result = pw_stream_connect(runtime.mixedOutputStream, PW_DIRECTION_INPUT, PW_ID_ANY,
      static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS),
      parameters, 1);
  if (result < 0) { destroyMixedOutputMeter(runtime); return systemError("cannot connect mixed output meter", result); }
  return {};
}

static std::string ensureDirectOutput(PipeWireRuntime &runtime) {
  auto arguments = OutputDistributionArguments{};
  if (runtime.options.outputConfiguration.mode == OutputMode::multiple) {
    auto policy = SampleRatePolicy{};
    { auto lock = std::scoped_lock(runtime.rateStateMutex); policy = runtime.configuredRatePolicy; }
    // In virtual routing the Processed playback stream supplies the clock
    // request. Direct follows that clock and retains its application links.
    arguments = makeDirectOutputArguments(runtime.options.filterName, runtime.options.channelCount,
        runtime.options.virtualOutput ? defaultSampleRatePolicy() : policy, runtime.options.virtualOutput);
    if (!arguments.error.empty()) return arguments.error;
  }
  if (arguments.arguments == runtime.directOutputArguments) {
    if (runtime.options.virtualOutput && runtime.directOutput && !runtime.mixedOutputStream) {
      const auto error = attachPipeWireDirectPlayback(*runtime.directOutput, pipeWireDistributionSerial(*runtime.outputVolume));
      return error.empty() ? createMixedOutputMeter(runtime) : error;
    }
    if (runtime.mixedOutputStream != nullptr) {
      const auto result = pw_stream_set_active(runtime.mixedOutputStream, true);
      if (result < 0) return systemError("cannot resume mixed output meter", result);
    }
    return {};
  }
  destroyMixedOutputMeter(runtime);
  runtime.directOutput.reset();
  runtime.directOutputArguments.clear();
  if (arguments.arguments.empty()) return {};
  runtime.directOutput = createPipeWireDirectOutput(runtime.core, arguments.arguments,
      [](pw_stream *, const spa_pod *props, void *data) {
        updateMasterVolume(*static_cast<PipeWireRuntime *>(data), props);
      }, [](const std::string &error, void *data) { failRuntime(*static_cast<PipeWireRuntime *>(data), error); }, &runtime,
      runtime.options.virtualOutput ? pipeWireDistributionSerial(*runtime.outputVolume) : 0);
  if (runtime.directOutput == nullptr) return systemError("cannot create direct output", -errno);
  runtime.directOutputArguments = std::move(arguments.arguments);
  if (!publishMasterVolume(runtime)) return "cannot initialize shared Direct controls";
  return createMixedOutputMeter(runtime);
}

static std::string createAudioStreams(PipeWireRuntime &runtime) {
  if (runtime.waitingForVirtualBus) return {};
  const auto graph = currentFilterGraphProperties(runtime);
  auto *inputProperties = makePipeWireProperties(graph.input);
  if (inputProperties == nullptr) {
    return "cannot allocate PipeWire filter-input properties";
  }
  runtime.inputStream =
      pw_stream_new(runtime.core, "PipeTune filter input", inputProperties);
  if (runtime.inputStream == nullptr) {
    return systemError("cannot create PipeWire filter input", -errno);
  }
  runtime.inputListener = {};
  pw_stream_add_listener(runtime.inputStream, &runtime.inputListener,
                         &runtime.inputEvents, &runtime.inputContext);
  runtime.inputListenerInstalled = true;

  const auto outputError = createOutputStream(runtime, graph);
  if (!outputError.empty()) {
    destroyAudioStreams(runtime);
    return outputError;
  }
  const auto inputError =
      connectStream(runtime, runtime.inputStream, PW_DIRECTION_INPUT,
                    graph.inputAutoconnect, graph.inputReconnect);
  if (!inputError.empty()) {
    destroyAudioStreams(runtime);
    return inputError;
  }
  if (usesDistribution(runtime.options) && !publishMasterVolume(runtime)) {
    destroyAudioStreams(runtime);
    return "cannot initialize multiple-output master volume";
  }
  return ensureDirectOutput(runtime);
}

static void distributionDestroyed(void *data) {
  auto &runtime = *static_cast<PipeWireRuntime *>(data);
  spa_hook_remove(&runtime.outputDistributionListener);
  runtime.outputDistribution = nullptr;
  failRuntime(runtime, "PipeWire output distribution stopped unexpectedly");
}

static void outputPathsChanged(const std::vector<PipeWireOutputPath> &paths, void *data) {
  auto &runtime = *static_cast<PipeWireRuntime *>(data);
  {
    auto lock = std::scoped_lock(runtime.outputStateMutex);
    runtime.outputPathSnapshots = paths;
  }
  runtime.outputRateMismatch = std::any_of(paths.begin(), paths.end(), [&](const auto &path) {
    return path.streamSerial > runtime.retiredOutputRateSerial && path.sampleRateMismatch;
  });
  // Combine copies raw PCM without converting between its streams' rates.
  // Recover independent renegotiations through the existing graph replacement.
  // Forcing resample.disable on PipeWire 1.0.5 would instead break compensation:
  // its delay buffer size is multiplied by the negotiated (then zero) raw rate.
  // https://github.com/PipeWire/pipewire/blob/1.0.5/src/modules/module-combine-stream.c
  if (runtime.outputRateMismatch)
    pw_loop_signal_event(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputGraphSource);
  requestControlStatusUpdate(runtime);
}

static std::string resumeConfiguredStreams(PipeWireRuntime &runtime);

static void distributionVolumeChanged(void *data) {
  auto &runtime = *static_cast<PipeWireRuntime *>(data);
  if (runtime.completed || !runtime.error.empty()) return;
  if (runtime.waitingForVirtualBus && pipeWireDistributionSerial(*runtime.outputVolume) != 0) {
    runtime.waitingForVirtualBus = false;
    const auto error = resumeConfiguredStreams(runtime);
    if (!error.empty()) return failRuntime(runtime, error);
    // Inventory and user requests may have arrived before the new bus did.
    auto *loop = pw_main_loop_get_loop(runtime.mainLoop);
    pw_loop_signal_event(loop, runtime.outputGraphSource);
    pw_loop_signal_event(loop, runtime.outputChangeSource);
  }
  finishReadinessCheck(runtime);
}

static std::string replaceOutputDistribution(PipeWireRuntime &runtime, const std::string &arguments) {
  if (!arguments.empty() && !runtime.outputVolume) {
    runtime.outputVolume = createPipeWireOutputVolume(runtime.core, runtime.options.filterName + ".distribution",
        [](const std::string &error, void *data) { failRuntime(*static_cast<PipeWireRuntime *>(data), error); },
        distributionVolumeChanged, &runtime, !runtime.options.virtualOutput);
    if (!runtime.outputVolume) return "cannot observe mixed-output volume";
  }
  if (runtime.outputVolume && !setPipeWireOutputVolume(*runtime.outputVolume, runtime.options.channelCount,
      runtime.masterVolume, !runtime.masterControlsInitialized || runtime.masterMute))
    return "cannot initialize mixed-output volume";
  if (runtime.outputVolume) {
    if (runtime.options.virtualOutput && runtime.directOutput) {
      const auto error = detachPipeWireDirectPlayback(*runtime.directOutput);
      if (!error.empty()) return error;
      destroyMixedOutputMeter(runtime);
    }
    preparePipeWireOutputVolume(*runtime.outputVolume);
    runtime.physicalVolumeReady.store(false, std::memory_order_release);
  }
  // Ignore late mismatch notifications from every generation being retired.
  for (const auto &path : runtime.outputPathSnapshots)
    runtime.retiredOutputRateSerial = std::max(runtime.retiredOutputRateSerial, path.streamSerial);
  runtime.outputRateMismatch = false;
  // Retain the previous default-output lease until a replacement module has
  // been constructed. Explicitly removed modules must not report a failure.
  auto *replacement = arguments.empty() ? nullptr : pw_context_load_module(runtime.context,
      "libpipewire-module-combine-stream", arguments.c_str(), nullptr);
  if (!arguments.empty() && replacement == nullptr)
    return systemError("cannot create output distribution", -errno);
  if (runtime.outputDistribution != nullptr) {
    spa_hook_remove(&runtime.outputDistributionListener);
    pw_impl_module_destroy(runtime.outputDistribution);
  }
  runtime.outputDistribution = replacement;
  runtime.waitingForVirtualBus = runtime.options.virtualOutput && replacement != nullptr;
  runtime.outputDistributionArguments = arguments;
  if (replacement != nullptr) {
    static const auto events = [] {
      auto value = pw_impl_module_events{}; value.version = PW_VERSION_IMPL_MODULE_EVENTS;
      value.destroy = distributionDestroyed; return value;
    }();
    runtime.outputDistributionListener = {};
    pw_impl_module_add_listener(replacement, &runtime.outputDistributionListener, &events, &runtime);
    if (runtime.outputPaths == nullptr)
      runtime.outputPaths = observePipeWireOutputPaths(runtime.core, runtime.options.filterName, outputPathsChanged, &runtime);
  } else {
    runtime.outputPaths.reset();
    auto lock = std::scoped_lock(runtime.outputStateMutex);
    runtime.outputPathSnapshots.clear();
  }
  return {};
}

static const AvailableOutputProfile *activeCardProfile(
    const PipeWireRuntime &runtime, const OutputCardIdentity &card) {
  const auto &profiles = runtime.availableOutputs.profiles;
  const auto found = std::find_if(profiles.begin(), profiles.end(), [&](const auto &profile) {
    return profile.card == card && profile.active;
  });
  return found == profiles.end() ? nullptr : &*found;
}

static bool cardIsPresent(const PipeWireRuntime &runtime, const OutputCardIdentity &card) {
  return std::any_of(runtime.availableOutputs.profiles.begin(), runtime.availableOutputs.profiles.end(),
      [&](const auto &profile) { return profile.card == card; });
}

static bool outputBelongsToCard(const AvailableOutput &output, const OutputCardIdentity &card);

static std::string verifyAppliedProfileOutputs(const PipeWireRuntime &runtime) {
  for (const auto &selection : runtime.profileTransition.requested) {
    const auto *active = activeCardProfile(runtime, selection.card);
    if (active == nullptr) {
      if (selection.allowMissingForRestore && !cardIsPresent(runtime, selection.card)) continue;
      return "the selected output card disappeared while applying its profile";
    }
    if (active->cardProfileName != selection.cardProfileName)
      return "the selected output profile changed while applying the output configuration";
    const auto expected = pipeWireOutputProfileNodeCount(*runtime.outputInventory, selection);
    const auto live = static_cast<std::size_t>(std::count_if(runtime.availableOutputs.outputs.begin(), runtime.availableOutputs.outputs.end(),
        [&](const auto &output) {
          return outputBelongsToCard(output, selection.card) && !output.device.channelPositions.empty();
        }));
    if (expected && live != *expected)
      return "the selected output profile no longer exposes its expected output Nodes";
    const auto replaced = std::find_if(runtime.profileTransition.replacedNodeSerials.begin(),
        runtime.profileTransition.replacedNodeSerials.end(), [&](const auto &item) { return item.first == selection.card; });
    if (expected && replaced != runtime.profileTransition.replacedNodeSerials.end()) {
      const auto fresh = static_cast<std::size_t>(std::count_if(runtime.availableOutputs.outputs.begin(), runtime.availableOutputs.outputs.end(),
          [&](const auto &output) {
            return outputBelongsToCard(output, selection.card) && !output.device.channelPositions.empty() &&
                std::find(replaced->second.begin(), replaced->second.end(), output.nodeSerial) == replaced->second.end();
          }));
      if (fresh < *expected) return "the selected output profile has not settled on new output Nodes";
    }
  }
  return {};
}

static std::string verifyAppliedProfiles(const PipeWireRuntime &runtime) {
  const auto outputError = verifyAppliedProfileOutputs(runtime);
  if (!outputError.empty()) return outputError;
  for (const auto &input : runtime.profileTransition.previousInputs) {
    if (cardIsPresent(runtime, input.card) &&
        pipeWireInputRoutes(*runtime.outputInventory, input.card) != input.routes)
      return "input settings changed while applying the output configuration";
  }
  return {};
}

static bool outputBelongsToCard(const AvailableOutput &output, const OutputCardIdentity &card) {
  const auto &identity = output.device.identity;
  return identity.api == card.api && identity.location == card.location &&
      identity.vendor == card.vendor && identity.product == card.product && identity.serial == card.serial;
}

static void queueProfileRestoration(PipeWireRuntime &runtime, OutputProfileSelection selection) {
  const auto found = std::find_if(runtime.pendingProfileRestorations.begin(),
      runtime.pendingProfileRestorations.end(), [&](const auto &pending) { return pending.card == selection.card; });
  if (found == runtime.pendingProfileRestorations.end())
    runtime.pendingProfileRestorations.push_back(std::move(selection));
  else *found = std::move(selection);
}

static void discardReplacedProfileRestorations(PipeWireRuntime &runtime,
    const OutputConfiguration &previous, const OutputConfiguration &next) {
  // A disconnected-card Cancel target has no output intent; keep it until an
  // explicit selection replaces it. A changed saved intent supersedes its old target.
  const auto intentFor = [](const OutputConfiguration &configuration, const OutputCardIdentity &card) {
    for (const auto &output : configuration.outputs)
      if (output.profileIntent && output.profileIntent->card == card)
        return std::optional<std::string>{output.profileIntent->outputKey};
    return std::optional<std::string>{};
  };
  std::erase_if(runtime.pendingProfileRestorations, [&](const auto &pending) {
    return intentFor(previous, pending.card) != intentFor(next, pending.card);
  });
}

static void completeProfileRequest(PipeWireRuntime &runtime, std::string error) {
  auto lock = std::scoped_lock(runtime.profileRequestMutex);
  runtime.profileRequestError = std::move(error);
  if (runtime.profileRequestCompletion) runtime.profileRequestCompletion->try_resolve();
}

static void stopProfileDeadline(PipeWireRuntime &runtime) {
  auto disabled = timespec{};
  pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeTimer,
      &disabled, &disabled, false);
}

static void finishProfileRestoration(PipeWireRuntime &runtime) {
  auto failure = std::move(runtime.profileTransition.failure);
  runtime.profileTransition = {};
  stopProfileDeadline(runtime);
  if (runtime.pendingProfileRollback) {
    {
      auto lock = std::scoped_lock(runtime.outputStateMutex);
      runtime.pendingProfileRestoreError = failure;
    }
    if (cardIsPresent(runtime, runtime.pendingPreviousProfile.card)) {
      runtime.pendingProfileRestorations.erase(std::remove_if(runtime.pendingProfileRestorations.begin(),
          runtime.pendingProfileRestorations.end(), [&](const auto &item) {
            return item.card == runtime.pendingPreviousProfile.card;
          }), runtime.pendingProfileRestorations.end());
    }
    runtime.pendingProfileRollback = false;
    runtime.pendingProfileRestoreActive = false;
    runtime.pendingProfileSettling = false;
    runtime.pendingProfileTargetObserved = false;
    runtime.pendingProfileRetryCount = 0;
    runtime.pendingInputRestoreScheduled = false;
    runtime.pendingInputRestoreAttempts = 0;
    runtime.pendingProfileInputRoutes.clear();
    runtime.pendingProfileOldNodeSerials.clear();
    runtime.requestedProfileRestorations.clear();
    runtime.outputTransitionActive.store(false, std::memory_order_release);
  }
  if (runtime.options.outputConfiguration.mode == OutputMode::multiple)
    pw_loop_signal_event(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputGraphSource);
  completeProfileRequest(runtime, std::move(failure));
  requestControlStatusUpdate(runtime);
}

static void beginProfileRestoration(PipeWireRuntime &runtime, std::string failure) {
  auto &transition = runtime.profileTransition;
  transition.failure = std::move(failure);
  transition.phase = PipeWireRuntime::ProfilePhase::restoring;
  transition.routeRestorationRequested.clear();
  transition.replacedNodeSerials.clear();
  auto delay = timespec{.tv_sec = kReadinessTimeoutSeconds, .tv_nsec = 0};
  auto interval = timespec{};
  pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeTimer,
      &delay, &interval, false);
  for (const auto &previous : transition.previous) {
    if (!cardIsPresent(runtime, previous.card)) {
      queueProfileRestoration(runtime, previous);
      continue;
    }
    const auto *active = activeCardProfile(runtime, previous.card);
    if (active != nullptr && active->cardProfileName != previous.cardProfileName) {
      auto serials = std::vector<std::uint64_t>{};
      for (const auto &output : runtime.availableOutputs.outputs)
        if (outputBelongsToCard(output, previous.card)) serials.push_back(output.nodeSerial);
      transition.replacedNodeSerials.emplace_back(previous.card, std::move(serials));
    }
    const auto error = setPipeWireOutputProfile(*runtime.outputInventory, previous);
    if (!error.empty()) transition.failure += "; cannot restore output profile: " + error;
  }
  if (transition.previous.empty()) finishProfileRestoration(runtime);
}

static void advanceProfileTransition(PipeWireRuntime &runtime) {
  auto &transition = runtime.profileTransition;
  if (transition.phase != PipeWireRuntime::ProfilePhase::applying &&
      transition.phase != PipeWireRuntime::ProfilePhase::restoring) return;
  const auto restoring = transition.phase == PipeWireRuntime::ProfilePhase::restoring;
  const auto &selections = restoring ? transition.previous : transition.requested;
  for (const auto &selection : selections) {
    const auto *active = activeCardProfile(runtime, selection.card);
    if (active == nullptr) {
      if (selection.allowMissingForRestore && !cardIsPresent(runtime, selection.card)) continue;
      if (!cardIsPresent(runtime, selection.card) && !restoring) {
        beginProfileRestoration(runtime, "the selected output card disconnected during profile change");
        advanceProfileTransition(runtime);
        return;
      }
      return;
    }
    if (active->cardProfileName != selection.cardProfileName) return;
    {
      const auto replaced = std::find_if(transition.replacedNodeSerials.begin(),
          transition.replacedNodeSerials.end(), [&](const auto &item) { return item.first == selection.card; });
      if (replaced != transition.replacedNodeSerials.end()) {
        const auto expected = pipeWireOutputProfileNodeCount(*runtime.outputInventory, selection);
        if (expected == 0 && std::any_of(runtime.availableOutputs.outputs.begin(), runtime.availableOutputs.outputs.end(),
            [&](const auto &output) { return outputBelongsToCard(output, selection.card); })) return;
        const auto ready = static_cast<std::size_t>(std::count_if(runtime.availableOutputs.outputs.begin(), runtime.availableOutputs.outputs.end(),
            [&](const auto &output) {
              return outputBelongsToCard(output, selection.card) && !output.device.channelPositions.empty() &&
                  std::find(replaced->second.begin(), replaced->second.end(), output.nodeSerial) == replaced->second.end();
            }));
        if (!expected && !selection.outputKey.empty() && !restoring && ready > 0) {
          beginProfileRestoration(runtime, "the card did not report how many output Nodes its profile exposes");
          advanceProfileTransition(runtime);
          return;
        }
        if (ready < expected.value_or(selection.outputKey.empty() ? 0U : 1U)) return;
      }
    }
  }
  for (const auto &input : transition.previousInputs) {
    if (!cardIsPresent(runtime, input.card)) continue;
    if (pipeWireInputRoutes(*runtime.outputInventory, input.card) == input.routes) continue;
    if (std::find(transition.routeRestorationRequested.begin(), transition.routeRestorationRequested.end(), input.card) ==
        transition.routeRestorationRequested.end()) {
      const auto error = restorePipeWireInputRoutes(*runtime.outputInventory, input.card, input.routes);
      if (!error.empty()) {
        if (restoring) transition.failure += "; cannot restore input: " + error;
        else {
          beginProfileRestoration(runtime, "cannot preserve input settings: " + error);
          advanceProfileTransition(runtime);
          return;
        }
      }
      transition.routeRestorationRequested.push_back(input.card);
    }
    return;
  }
  if (restoring) return finishProfileRestoration(runtime);
  if (transition.replacedNodeSerials.empty()) {
    transition.phase = PipeWireRuntime::ProfilePhase::prepared;
    stopProfileDeadline(runtime);
    completeProfileRequest(runtime, {});
    requestControlStatusUpdate(runtime);
    return;
  }
  // The session manager also reacts to Profile and Route notifications. Its
  // first cached route can arrive after our restoration ack. Confirm the same
  // input state across that policy round, before exposing a prepared change.
  transition.phase = PipeWireRuntime::ProfilePhase::settling;
  auto settle = timespec{.tv_sec = 0, .tv_nsec = 300000000};
  auto interval = timespec{};
  const auto armed = pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeTimer,
      &settle, &interval, false);
  if (armed < 0) {
    beginProfileRestoration(runtime, systemError("cannot arm input-settle check", armed));
    advanceProfileTransition(runtime);
  }
}

static void profileChangeRequested(void *data, std::uint64_t) {
  auto &runtime = *static_cast<PipeWireRuntime *>(data);
  auto selections = std::vector<OutputProfileSelection>{};
  auto expectedInventory = std::optional<std::uint64_t>{};
  auto action = PipeWireRuntime::ProfileRequestAction::apply;
  {
    auto lock = std::scoped_lock(runtime.profileRequestMutex);
    action = runtime.profileRequestAction;
    selections = runtime.profileRequestSelections;
    expectedInventory = runtime.profileRequestInventoryRevision;
  }
  if (action == PipeWireRuntime::ProfileRequestAction::finalize) {
    const auto error = verifyAppliedProfiles(runtime);
    if (!error.empty()) return completeProfileRequest(runtime, error);
    for (const auto &selection : runtime.profileTransition.requested)
      std::erase_if(runtime.pendingProfileRestorations,
          [&](const auto &pending) { return pending.card == selection.card; });
    for (auto &selection : runtime.profileTransition.missingRestorations)
      queueProfileRestoration(runtime, std::move(selection));
    runtime.profileTransition = {};
    stopProfileDeadline(runtime);
    completeProfileRequest(runtime, {});
    requestControlStatusUpdate(runtime);
    return;
  }
  if (action == PipeWireRuntime::ProfileRequestAction::verify) {
    auto error = verifyAppliedProfiles(runtime);
    if (error.empty() && runtime.options.outputConfiguration.mode == OutputMode::multiple) {
      const auto resolved = resolveConfiguredOutputs(runtime.options.outputConfiguration, runtime.availableOutputs.outputs);
      for (auto index = std::size_t{0}; index < resolved.size(); ++index) {
        const auto &output = runtime.options.outputConfiguration.outputs[index];
        if (!output.enabled || !output.profileIntent) continue;
        if (std::none_of(runtime.profileTransition.requested.begin(), runtime.profileTransition.requested.end(),
                [&](const auto &selection) { return selection.card == output.profileIntent->card; })) continue;
        if (resolved[index].state != OutputConnectionState::connected) {
          error = "the selected output disappeared while applying its configuration";
          break;
        }
      }
    }
    completeProfileRequest(runtime, std::move(error));
    return;
  }
  if (action == PipeWireRuntime::ProfileRequestAction::rollback) {
    beginProfileRestoration(runtime, std::move(runtime.profileTransition.failure));
    advanceProfileTransition(runtime);
    return;
  }
  if (expectedInventory && *expectedInventory != runtime.outputInventoryRevision)
    return completeProfileRequest(runtime, "output inventory changed; refresh device configuration before applying");
  auto &transition = runtime.profileTransition;
  transition = {};
  transition.phase = PipeWireRuntime::ProfilePhase::applying;
  transition.requested = std::move(selections);
  auto error = std::string{};
  for (const auto &selection : transition.requested) {
    const auto *active = activeCardProfile(runtime, selection.card);
    if (active == nullptr) {
      if (!cardIsPresent(runtime, selection.card) && selection.allowMissingForRestore) {
        transition.missingRestorations.push_back(selection);
        continue;
      }
      error = "the selected output card is unavailable";
      break;
    }
    transition.previous.push_back({.card = selection.card,
        .cardProfileName = active->cardProfileName, .outputKey = active->outputKey,
        .allowMissingForRestore = true});
    transition.previousInputs.push_back({selection.card,
        pipeWireInputRoutes(*runtime.outputInventory, selection.card)});
    if (active->cardProfileName != selection.cardProfileName) {
      auto serials = std::vector<std::uint64_t>{};
      for (const auto &output : runtime.availableOutputs.outputs)
        if (outputBelongsToCard(output, selection.card)) serials.push_back(output.nodeSerial);
      transition.replacedNodeSerials.emplace_back(selection.card, std::move(serials));
    }
    error = setPipeWireOutputProfile(*runtime.outputInventory, selection);
    if (!error.empty()) break;
  }
  if (!error.empty()) {
    beginProfileRestoration(runtime, std::move(error));
    advanceProfileTransition(runtime);
    return;
  }
  auto delay = timespec{.tv_sec = kReadinessTimeoutSeconds, .tv_nsec = 0};
  auto interval = timespec{};
  const auto armed = pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop),
      runtime.outputChangeTimer, &delay, &interval, false);
  if (armed < 0) {
    beginProfileRestoration(runtime, systemError("cannot arm profile deadline", armed));
    advanceProfileTransition(runtime);
    return;
  }
  advanceProfileTransition(runtime);
}

static void completeOutputRequest(PipeWireRuntime &runtime, std::string error) {
  {
    auto lock = std::scoped_lock(runtime.outputRequestMutex);
    runtime.outputRequestError = std::move(error);
    runtime.outputRequestCompleted = true;
    if (runtime.outputRequestCompletion) runtime.outputRequestCompletion->try_resolve();
  }
}

static void finishOutputChange(PipeWireRuntime &runtime) {
  if (!runtime.previousOutput.has_value() || (!runtime.outputRollingBack && !runtime.outputFailure.empty())) return;
  if (!runtime.outputRollingBack && runtime.profileTransition.phase == PipeWireRuntime::ProfilePhase::prepared) {
    const auto error = verifyAppliedProfiles(runtime);
    if (!error.empty()) {
      runtime.outputFailure = error;
      pw_loop_signal_event(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeSource);
      return;
    }
  }
  auto lock = std::scoped_lock(runtime.pipelineMutationMutex);
  if (!runtime.outputRollingBack) {
    runtime.pipeline.commitStaged();
    if (runtime.resumeDspOnOutputCommit) runtime.pipeline.setMasterBypass(false);
    discardReplacedProfileRestorations(runtime, *runtime.previousOutput, runtime.options.outputConfiguration);
    runtime.configurationRevision.fetch_add(1, std::memory_order_release);
    runtime.retiredOverrunFrames += runtime.previousAudioBuffers->ring.overrunFrames();
    runtime.retiredUnderrunFrames += runtime.previousAudioBuffers->ring.underrunFrames();
  }
  runtime.previousAudioBuffers.reset();
  runtime.previousOutput.reset();
  runtime.previousPreset.clear();
  runtime.previousConfigurationError.clear();
  runtime.outputRollingBack = false;
  auto disabled = timespec{};
  pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeTimer, &disabled, &disabled, false);
  completeOutputRequest(runtime, std::exchange(runtime.outputFailure, {}));
  requestControlStatusUpdate(runtime);
}

static OutputDistributionArguments distributionArguments(const PipeWireRuntime &runtime,
                                                         const OutputConfiguration &configuration) {
  if (!runtime.options.virtualOutput && configuration.mode != OutputMode::multiple) return {};
  return makeOutputDistributionArguments(runtime.options.filterName + ".distribution",
      runtime.options.filterName, configuration, runtime.availableOutputs.outputs, runtime.options.virtualOutput);
}

static std::string resumeConfiguredStreams(PipeWireRuntime &runtime) {
  if (runtime.inputStream == nullptr) return createAudioStreams(runtime);
  // The retained input will not receive another format event just because
  // its DSP buffers changed. Configure the new converters while it is idle.
  const auto rate = runtime.inputStreamSampleRate.load(std::memory_order_acquire);
  if (runtime.inputFormatReady && runtime.rateBridgeStreamRate == 0 && !applyNegotiatedStreamRate(runtime, true, rate))
    return "cannot restore the negotiated input rate after output reconfiguration";
  const auto error = createOutputStream(runtime, currentFilterGraphProperties(runtime));
  if (!error.empty()) return error;
  const auto directError = ensureDirectOutput(runtime);
  if (!directError.empty()) return directError;
  // Negotiate the replacement even if no desktop application is playing yet.
  if (!setInputAlwaysProcess(runtime, true)) return "cannot schedule the Processed input";
  const auto active = pw_stream_set_active(runtime.inputStream, true);
  return active < 0 ? systemError("cannot resume capture after output reconfiguration", active) : std::string{};
}

static std::string rebuildOutputStreams(PipeWireRuntime &runtime) {
  if (usesDistribution(runtime.options)) {
    const auto arguments = distributionArguments(runtime, runtime.options.outputConfiguration);
    if (!arguments.error.empty()) return arguments.error;
    const auto error = replaceOutputDistribution(runtime, arguments.arguments);
    if (!error.empty() || runtime.waitingForVirtualBus) return error;
  }
  const auto streamError = resumeConfiguredStreams(runtime);
  if (!streamError.empty()) return streamError;
  // In single mode, restore OS selection only after its new filter exists.
  if (!usesDistribution(runtime.options))
    return replaceOutputDistribution(runtime, {});
  return {};
}

static void outputChangeRequested(void *data, std::uint64_t) {
  auto &runtime = *static_cast<PipeWireRuntime *>(data);
  if (runtime.completed || !runtime.error.empty()) return;
  if (runtime.waitingForVirtualBus && runtime.outputFailure.empty()) return;
  auto lock = std::unique_lock(runtime.pipelineMutationMutex);
  if (runtime.profileTransition.phase == PipeWireRuntime::ProfilePhase::prepared &&
      !runtime.previousOutput.has_value()) {
    const auto error = verifyAppliedProfiles(runtime);
    if (!error.empty()) return completeOutputRequest(runtime, error);
  }
  if (runtime.previousOutput.has_value()) {
    if (runtime.outputRollingBack || runtime.outputFailure.empty()) return;
    runtime.outputRollingBack = true;
    destroyAudioStreams(runtime, runtime.options.virtualOutput);
    runtime.retiredOverrunFrames += runtime.audioBuffers->ring.overrunFrames();
    runtime.retiredUnderrunFrames += runtime.audioBuffers->ring.underrunFrames();
    runtime.audioBuffers = std::move(runtime.previousAudioBuffers);
    runtime.pipeline.rollbackStaged();
    runtime.options.outputConfiguration = *runtime.previousOutput;
    runtime.options.channelCount = runtime.previousOutputWidth;
    runtime.dspSampleRate.store(runtime.previousOutputRate, std::memory_order_release);
    runtime.processingMode = runtime.previousProcessingMode;
    runtime.activePreset = std::move(runtime.previousPreset);
    runtime.configurationError = std::move(runtime.previousConfigurationError);
    runtime.presetReloadPending = runtime.previousPresetReloadPending;
  } else {
    auto configuration = OutputConfiguration{};
    auto expectedRevision = std::optional<std::uint64_t>{};
    auto preset = std::optional<std::filesystem::path>{};
    auto prepared = std::unique_ptr<DspPipeline>{};
    {
      auto requestLock = std::scoped_lock(runtime.outputRequestMutex);
      if (!runtime.requestedOutput.has_value() || runtime.outputRequestCompleted) return;
      configuration = *runtime.requestedOutput;
      expectedRevision = runtime.requestedOutputRevision;
      preset = runtime.requestedOutputPreset;
      prepared = std::move(runtime.requestedOutputPipeline);
    }
    if (expectedRevision.has_value() && *expectedRevision != runtime.configurationRevision.load(std::memory_order_acquire))
      return completeOutputRequest(runtime, "configuration changed; refresh output settings before applying them");
    const auto error = validateOutputConfiguration(configuration);
    if (!error.empty()) return completeOutputRequest(runtime, error);
    if (configuration == runtime.options.outputConfiguration && !preset.has_value()) return completeOutputRequest(runtime, {});
    if (streamChannelCount(runtime.options, true) != 2)
      return completeOutputRequest(runtime, "live output configuration requires stereo desktop input");
    if (configuration.mode == OutputMode::multiple &&
        (!runtime.outputInventoryReady || !runtime.availableOutputs.error.empty()))
      return completeOutputRequest(runtime, "output device inventory is unavailable");
    const auto width = outputDspChannelCount(configuration);
    if (!preset.has_value() && configuration.mode == runtime.options.outputConfiguration.mode && width == runtime.options.channelCount) {
      const auto arguments = distributionArguments(runtime, configuration);
      if (!arguments.error.empty()) return completeOutputRequest(runtime, arguments.error);
      if (arguments.arguments == runtime.outputDistributionArguments) {
        // Labels and retained choices in single mode do not alter the graph.
        discardReplacedProfileRestorations(runtime, runtime.options.outputConfiguration, configuration);
        runtime.options.outputConfiguration = std::move(configuration);
        runtime.configurationRevision.fetch_add(1, std::memory_order_release);
        completeOutputRequest(runtime, {});
        requestControlStatusUpdate(runtime);
        return;
      }
    }
    const auto sampleRate = runtime.dspSampleRate.load(std::memory_order_acquire);
    if (!prepared) return completeOutputRequest(runtime, "output replacement was not prepared");
    if (prepared->sampleRate() != static_cast<float>(sampleRate))
      return completeOutputRequest(runtime, "sample rate changed while preparing outputs; retry the change");
    auto buffers = std::unique_ptr<PipeWireAudioBuffers>{};
    try {
      buffers = std::make_unique<PipeWireAudioBuffers>(runtime.options.inferChannelsFromPreset
          ? prepared->maxChannels() : width,
          runtime.options.inferChannelsFromPreset ? prepared->outputChannelCount() : width,
          runtime.options.ringCapacityFrames, runtime.options.maxFrames);
    } catch (const std::exception &exception) {
      return completeOutputRequest(runtime, std::string("cannot prepare output audio buffers: ") + exception.what());
    }
    destroyAudioStreams(runtime, runtime.options.virtualOutput);
    runtime.previousOutput = runtime.options.outputConfiguration;
    runtime.previousOutputWidth = runtime.options.channelCount;
    runtime.previousOutputRate = sampleRate;
    runtime.previousProcessingMode = runtime.processingMode;
    runtime.previousPreset = runtime.activePreset;
    runtime.previousConfigurationError = runtime.configurationError;
    runtime.previousPresetReloadPending = runtime.presetReloadPending;
    runtime.previousAudioBuffers = std::move(runtime.audioBuffers);
    runtime.audioBuffers = std::move(buffers);
    if (preset.has_value()) {
      runtime.processingMode = prepared->recipe() ? ProcessingMode::preset : ProcessingMode::bypass;
      runtime.activePreset = preset->string();
      runtime.configurationError.clear();
      runtime.presetReloadPending = false;
    }
    runtime.pipeline.stageReplacement(std::move(prepared));
    runtime.options.outputConfiguration = std::move(configuration);
    runtime.options.channelCount = width;
    runtime.options.inputChannelCount = 2;
  }
  runtime.processedInputFrames = 0;
  runtime.rateBridgeStreamRate = 0;
  runtime.rateBridgeDspRate = 0;
  runtime.silenceNextRateBridge = true;
  runtime.outputPolicyReset = false;
  runtime.dspIdleState.replaceActivity(runtime.processingMode == ProcessingMode::preset ? DspActivity::active : DspActivity::bypassed);
  refreshPipeWireDspLatency(runtime);
  auto delay = timespec{.tv_sec = kReadinessTimeoutSeconds, .tv_nsec = 0};
  auto interval = timespec{};
  const auto timerResult = pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop),
      runtime.outputChangeTimer, &delay, &interval, false);
  if (timerResult < 0) return failRuntime(runtime, systemError("cannot arm output-change deadline", timerResult));
  lock.unlock();
  const auto error = rebuildOutputStreams(runtime);
  if (!error.empty()) failRuntime(runtime, error);
}

static void applyOutputInventory(void *data, std::uint64_t) {
  auto &runtime = *static_cast<PipeWireRuntime *>(data);
  if (runtime.profileTransition.phase != PipeWireRuntime::ProfilePhase::idle) return;
  if (runtime.completed || runtime.waitingForVirtualBus || !usesDistribution(runtime.options)) return;
  if (!runtime.availableOutputs.error.empty()) return failRuntime(runtime, runtime.availableOutputs.error);
  const auto arguments = distributionArguments(runtime, runtime.options.outputConfiguration);
  if (!arguments.error.empty()) return failRuntime(runtime, arguments.error);
  if (!runtime.outputPolicyReset && !runtime.outputRateMismatch && runtime.outputDistribution != nullptr &&
      arguments.arguments == runtime.outputDistributionArguments) return;
  if (runtime.outputPolicyReset) {
    // A restarted session manager cannot reuse the old port configuration.
    // Recreate owned streams, retaining the DSP layout and master controls.
    destroyAudioStreams(runtime);
    runtime.outputPolicyReset = false;
  } else {
    destroyOutputStream(runtime);
  }
  // Device or negotiated-rate changes replace the private distribution and its feeding stream.
  // Keep the public input alive so application links, the default-output lease
  // and the master controls survive across both WirePlumber versions.
  const auto distributionError = replaceOutputDistribution(runtime, arguments.arguments);
  if (!distributionError.empty()) return failRuntime(runtime, distributionError);
  if (runtime.waitingForVirtualBus) return;
  const auto error = runtime.inputStream == nullptr ? createAudioStreams(runtime) :
      createOutputStream(runtime, currentFilterGraphProperties(runtime));
  if (!error.empty()) return failRuntime(runtime, error);
  const auto active = pw_stream_set_active(runtime.inputStream, true);
  if (active < 0) failRuntime(runtime, systemError("cannot resume capture after output reconfiguration", active));
}

static void setPendingProfileRestoreError(PipeWireRuntime &runtime, std::string error) {
  auto lock = std::scoped_lock(runtime.outputStateMutex);
  runtime.pendingProfileRestoreError = std::move(error);
}

static bool advancePendingProfileRestorations(PipeWireRuntime &runtime) {
  if (runtime.pendingProfileRestoreActive) {
    const auto &requested = runtime.requestedProfileRestorations.front();
    const auto *active = activeCardProfile(runtime, requested.first);
    if (active != nullptr && active->cardProfileName == requested.second) {
      runtime.pendingProfileTargetObserved = true;
      const auto expected = pipeWireOutputProfileNodeCount(*runtime.outputInventory,
          {.card = requested.first, .cardProfileName = requested.second,
           .outputKey = active->outputKey, .allowMissingForRestore = true});
      if (expected == 0 && std::any_of(runtime.availableOutputs.outputs.begin(), runtime.availableOutputs.outputs.end(),
          [&](const auto &output) { return outputBelongsToCard(output, requested.first); })) return true;
      const auto ready = static_cast<std::size_t>(std::count_if(runtime.availableOutputs.outputs.begin(), runtime.availableOutputs.outputs.end(),
          [&](const auto &output) {
            return outputBelongsToCard(output, requested.first) && !output.device.channelPositions.empty() &&
                std::find(runtime.pendingProfileOldNodeSerials.begin(), runtime.pendingProfileOldNodeSerials.end(),
                    output.nodeSerial) == runtime.pendingProfileOldNodeSerials.end();
          }));
      if (expected && ready < *expected) return true;
      if (pipeWireInputRoutes(*runtime.outputInventory, requested.first) != runtime.pendingProfileInputRoutes) {
        if (!runtime.pendingInputRestoreScheduled && !runtime.pendingProfileSettling) {
          // Let initial policy enumeration finish before restoring the input.
          // Until its acknowledgement is observed, queued older writes may
          // replace it. The timer bounds retries; observed later edits still
          // cancel the restoration in the normal settling phase.
          runtime.pendingInputRestoreScheduled = true;
          auto settle = timespec{.tv_sec = 0, .tv_nsec = 300000000};
          auto interval = timespec{};
          const auto armed = pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop),
              runtime.outputChangeTimer, &settle, &interval, false);
          if (armed < 0) {
            runtime.pendingProfileRollback = true;
            runtime.profileTransition = {};
            runtime.profileTransition.previous.push_back(runtime.pendingPreviousProfile);
            runtime.profileTransition.previousInputs.push_back({requested.first, runtime.pendingProfileInputRoutes});
            beginProfileRestoration(runtime, systemError("cannot arm pending input-settle check", armed));
            advanceProfileTransition(runtime);
            return true;
          }
        }
        return true;
      }
      if (!runtime.pendingProfileSettling) {
        runtime.pendingProfileSettling = true;
        auto settle = timespec{.tv_sec = 0, .tv_nsec = 300000000};
        auto interval = timespec{};
        pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeTimer,
            &settle, &interval, false);
      }
      return true;
    }
    if (cardIsPresent(runtime, requested.first)) {
      if (!runtime.pendingProfileTargetObserved) return true;
      auto failure = std::string{};
      if (runtime.pendingProfileRetryCount < 2) {
        auto retry = OutputProfileSelection{.card = requested.first, .cardProfileName = requested.second,
            .outputKey = {}, .allowMissingForRestore = true};
        runtime.pendingProfileOldNodeSerials.clear();
        for (const auto &output : runtime.availableOutputs.outputs)
          if (outputBelongsToCard(output, requested.first))
            runtime.pendingProfileOldNodeSerials.push_back(output.nodeSerial);
        const auto error = setPipeWireOutputProfile(*runtime.outputInventory, retry);
        if (error.empty()) {
          ++runtime.pendingProfileRetryCount;
          runtime.pendingProfileSettling = false;
          runtime.pendingProfileTargetObserved = false;
          runtime.pendingInputRestoreScheduled = false;
          runtime.pendingInputRestoreAttempts = 0;
          auto delay = timespec{.tv_sec = kReadinessTimeoutSeconds, .tv_nsec = 0};
          auto interval = timespec{};
          pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeTimer,
              &delay, &interval, false);
          return true;
        }
        failure = "cannot reapply saved output profile: " + error;
      } else failure = "saved output profile was repeatedly overridden after reconnect";
      runtime.pendingProfileRestorations.erase(std::remove_if(runtime.pendingProfileRestorations.begin(),
          runtime.pendingProfileRestorations.end(), [&](const auto &item) { return item.card == requested.first; }),
          runtime.pendingProfileRestorations.end());
      runtime.pendingProfileRollback = true;
      runtime.profileTransition = {};
      runtime.profileTransition.previous.push_back(runtime.pendingPreviousProfile);
      runtime.profileTransition.previousInputs.push_back({requested.first, runtime.pendingProfileInputRoutes});
      beginProfileRestoration(runtime, std::move(failure));
      advanceProfileTransition(runtime);
      return true;
    }
    runtime.requestedProfileRestorations.clear();
    runtime.pendingProfileOldNodeSerials.clear();
    runtime.pendingProfileInputRoutes.clear();
    runtime.pendingInputRestoreScheduled = false;
    runtime.pendingInputRestoreAttempts = 0;
    runtime.pendingProfileRestoreActive = false;
    runtime.pendingProfileSettling = false;
    runtime.pendingProfileTargetObserved = false;
    runtime.pendingProfileRetryCount = 0;
    runtime.outputTransitionActive.store(false, std::memory_order_release);
    stopProfileDeadline(runtime);
  }
  if (runtime.outputTransitionActive.load(std::memory_order_acquire) ||
      runtime.profileTransition.phase != PipeWireRuntime::ProfilePhase::idle) return false;
  for (auto &pending : runtime.pendingProfileRestorations) {
    if (!cardIsPresent(runtime, pending.card)) continue;
    const auto *active = activeCardProfile(runtime, pending.card);
    if (active == nullptr) continue;
    const auto alreadyRestored = pending.cardProfileName.empty() ?
        active->outputKey == pending.outputKey : active->cardProfileName == pending.cardProfileName;
    if (alreadyRestored) {
      const auto card = pending.card;
      runtime.pendingProfileRestorations.erase(std::remove_if(runtime.pendingProfileRestorations.begin(),
          runtime.pendingProfileRestorations.end(), [&](const auto &item) { return item.card == card; }),
          runtime.pendingProfileRestorations.end());
      return advancePendingProfileRestorations(runtime);
    }
    auto candidates = std::vector<const AvailableOutputProfile *>{};
    for (const auto &profile : runtime.availableOutputs.profiles) {
      if (profile.card != pending.card || !profile.available || !profile.preservesInput) continue;
      if ((!pending.cardProfileName.empty() && profile.cardProfileName == pending.cardProfileName) ||
          (!pending.outputKey.empty() && profile.outputKey == pending.outputKey))
        candidates.push_back(&profile);
    }
    if (candidates.size() != 1) {
      setPendingProfileRestoreError(runtime, candidates.empty() ?
          "saved output profile is unavailable after reconnect; choose another profile" :
          "multiple saved output profiles match after reconnect; choose one");
      continue;
    }
    auto selection = pending;
    selection.cardProfileName = candidates.front()->cardProfileName;
    selection.allowMissingForRestore = true;
    runtime.pendingPreviousProfile = {.card = active->card,
        .cardProfileName = active->cardProfileName, .outputKey = active->outputKey,
        .allowMissingForRestore = true};
    runtime.pendingProfileOldNodeSerials.clear();
    for (const auto &output : runtime.availableOutputs.outputs)
      if (outputBelongsToCard(output, selection.card)) runtime.pendingProfileOldNodeSerials.push_back(output.nodeSerial);
    runtime.pendingProfileInputRoutes = pipeWireInputRoutes(*runtime.outputInventory, selection.card);
    runtime.pendingInputRestoreScheduled = false;
    runtime.pendingInputRestoreAttempts = 0;
    if (!setPipeWireOutputProfile(*runtime.outputInventory, selection).empty()) continue;
    runtime.pendingProfileRestoreActive = true;
    runtime.pendingProfileSettling = false;
    runtime.pendingProfileTargetObserved = false;
    runtime.pendingProfileRetryCount = 0;
    setPendingProfileRestoreError(runtime, {});
    runtime.outputTransitionActive.store(true, std::memory_order_release);
    runtime.requestedProfileRestorations.emplace_back(selection.card, selection.cardProfileName);
    auto delay = timespec{.tv_sec = kReadinessTimeoutSeconds, .tv_nsec = 0};
    auto interval = timespec{};
    if (pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeTimer,
            &delay, &interval, false) < 0) {
      runtime.pendingProfileRestoreActive = false;
      runtime.pendingProfileSettling = false;
      runtime.pendingProfileTargetObserved = false;
      runtime.outputTransitionActive.store(false, std::memory_order_release);
      runtime.requestedProfileRestorations.clear();
      runtime.pendingProfileOldNodeSerials.clear();
      runtime.pendingProfileInputRoutes.clear();
      runtime.pendingInputRestoreScheduled = false;
      runtime.pendingInputRestoreAttempts = 0;
      return false;
    }
    return true;
  }
  return false;
}

static void outputInventoryChanged(const OutputInventoryResult &snapshot, void *data) {
  auto &runtime = *static_cast<PipeWireRuntime *>(data);
  auto inventoryChanged = false;
  auto previousProfiles = std::vector<AvailableOutputProfile>{};
  {
    auto lock = std::scoped_lock(runtime.outputStateMutex);
    previousProfiles = runtime.availableOutputs.profiles;
    const auto restoreCandidateAppeared = std::any_of(snapshot.profiles.begin(), snapshot.profiles.end(),
        [&](const auto &profile) {
          if (!profile.active || std::any_of(previousProfiles.begin(), previousProfiles.end(),
              [&](const auto &previous) { return previous.card == profile.card && previous.active; })) return false;
          return std::any_of(runtime.pendingProfileRestorations.begin(), runtime.pendingProfileRestorations.end(),
              [&](const auto &pending) { return pending.card == profile.card; }) ||
              std::any_of(runtime.options.outputConfiguration.outputs.begin(), runtime.options.outputConfiguration.outputs.end(),
              [&](const auto &output) { return output.profileIntent && output.profileIntent->card == profile.card; });
        });
    if (restoreCandidateAppeared) runtime.profileRestoreDecisionPending.store(true, std::memory_order_release);
    inventoryChanged = !runtime.outputInventoryReady || runtime.availableOutputs.outputs != snapshot.outputs ||
        runtime.availableOutputs.error != snapshot.error;
    if (inventoryChanged || runtime.availableOutputs.profiles != snapshot.profiles)
      ++runtime.outputInventoryRevision;
    runtime.availableOutputs = snapshot;
    runtime.outputInventoryReady = true;
  }
  for (const auto &profile : snapshot.profiles) {
    if (!profile.active || std::any_of(previousProfiles.begin(), previousProfiles.end(),
        [&](const auto &previous) { return previous.card == profile.card && previous.active; })) continue;
    for (const auto &output : runtime.options.outputConfiguration.outputs) {
      if (!output.profileIntent || output.profileIntent->card != profile.card) continue;
      if (std::none_of(runtime.pendingProfileRestorations.begin(), runtime.pendingProfileRestorations.end(),
              [&](const auto &pending) { return pending.card == profile.card; }))
        queueProfileRestoration(runtime, {.card = profile.card, .cardProfileName = {},
            .outputKey = output.profileIntent->outputKey, .allowMissingForRestore = true});
      break;
    }
  }
  advanceProfileTransition(runtime);
  if (runtime.profileTransition.phase != PipeWireRuntime::ProfilePhase::idle) {
    // A stream rebuild or rollback can still be waiting for the physical
    // volume snapshot after its policy acknowledgement. The final inventory
    // notification must complete it while the profile transaction is prepared.
    if (runtime.profileTransition.phase == PipeWireRuntime::ProfilePhase::prepared && runtime.previousOutput)
      finishReadinessCheck(runtime);
    runtime.profileRestoreDecisionPending.store(false, std::memory_order_release);
    requestControlStatusUpdate(runtime);
    return;
  }
  if (advancePendingProfileRestorations(runtime)) {
    runtime.profileRestoreDecisionPending.store(false, std::memory_order_release);
    requestControlStatusUpdate(runtime);
    return;
  }
  runtime.profileRestoreDecisionPending.store(false, std::memory_order_release);
  requestControlStatusUpdate(runtime);
  finishReadinessCheck(runtime);
  if (!usesDistribution(runtime.options)) return;
  const auto generation = pipeWireOutputPolicyGeneration(*runtime.outputInventory);
  if (generation != runtime.outputPolicyGeneration) {
    runtime.outputPolicyGeneration = generation;
    runtime.outputPolicyReset = true;
  }
  if (!inventoryChanged && !runtime.outputPolicyReset) return;
  pw_loop_signal_event(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputGraphSource);
}

static ControlDspBackendAvailability controlDspBackendAvailability(
    DspBackendKind kind, const DspBackendLoadResult &result) {
  auto cpuRequirement = result.cpuRequirement;
  if (cpuRequirement.empty()) {
    cpuRequirement = kind == DspBackendKind::scalar ? "none" : "unknown";
  }
  auto error = result.error;
  if (result.backend == nullptr && error.empty()) {
    error = std::string(dspBackendName(kind)) +
            " DSP backend is unavailable";
  }
  return {.kind = kind,
          .available = result.backend != nullptr,
          .cpuRequirement = std::move(cpuRequirement),
          .error = std::move(error)};
}

static ControlDspVariantAvailability controlDspVariantAvailability(
    const DspBackendLoadResult &result) {
  auto cpuRequirement = result.cpuRequirement;
  if (cpuRequirement.empty()) {
    cpuRequirement = result.variant == DspBackendVariant::scalar
                         ? "none"
                         : "unknown";
  }
  auto error = result.error;
  if (result.backend == nullptr && error.empty()) {
    error = "DSP variant " +
            std::string(dspBackendVariantName(result.variant)) +
            " is unavailable";
  }
  return {.variant = result.variant,
          .available = result.backend != nullptr,
          .cpuSupported = result.cpuSupported,
          .cpuRequirement = std::move(cpuRequirement),
          .error = std::move(error)};
}

static ControlRuntimeStatus controlStatus(PipeWireRuntime &runtime) {
  // Preset entry strings belong to the pipeline. Retain it while copying
  // status because rate renegotiation can replace it on the PipeWire thread.
  auto pipelineLock = std::scoped_lock(runtime.pipelineMutationMutex);
  const auto input = snapshotInputTelemetry(
      runtime.inputTelemetry, currentMonotonicNanoseconds(),
      currentUnixMilliseconds());
  const auto inputNegotiated =
      runtime.inputFormatNegotiated.load(std::memory_order_acquire);
  const auto inputSampleRate =
      runtime.inputStreamSampleRate.load(std::memory_order_acquire);
  const auto dspPerformance = runtime.pipeline.performanceCounters();
  auto ratePolicy = SampleRatePolicy{};
  auto rateTransitioning = false;
  auto rateError = std::string{};
  {
    auto lock = std::scoped_lock(runtime.rateStateMutex);
    ratePolicy = runtime.configuredRatePolicy;
    rateTransitioning = runtime.rateTransitioning;
    rateError = runtime.rateError;
  }
  auto configuredBackend = DspBackendKind::scalar;
  auto configuredVariant = DspSimdVariant::automatic;
  auto effectiveBackend = std::optional<DspBackendKind>{};
  auto effectiveVariant = std::optional<DspBackendVariant>{};
  auto backendFallback = false;
  auto backendError = std::string{};
  auto availableBackends =
      std::array<ControlDspBackendAvailability, 2>{};
  auto availableVariants = std::vector<ControlDspVariantAvailability>{};
  {
    auto lock = std::scoped_lock(runtime.dspBackendStateMutex);
    configuredBackend = runtime.dspBackendState.configuredBackend;
    configuredVariant = runtime.dspBackendState.configuredSimdVariant;
    effectiveBackend = runtime.dspBackendState.effectiveBackend;
    effectiveVariant = runtime.dspBackendState.effectiveVariant;
    backendFallback = runtime.dspBackendState.fallback;
    backendError = runtime.dspBackendState.error;
    availableBackends = {
        controlDspBackendAvailability(DspBackendKind::scalar,
                                      runtime.dspBackendState.backends.scalar),
        controlDspBackendAvailability(DspBackendKind::simd,
                                      runtime.dspBackendState.backends.simd)};
    availableVariants.reserve(
        runtime.dspBackendState.backends.simdVariants.size() + 1);
    availableVariants.push_back(controlDspVariantAvailability(
        runtime.dspBackendState.backends.scalar));
    for (const auto &variant :
         runtime.dspBackendState.backends.simdVariants) {
      availableVariants.push_back(controlDspVariantAvailability(variant));
    }
  }
  const auto sampleRate =
      runtime.dspSampleRate.load(std::memory_order_acquire);
  const auto graphSampleRate =
      runtime.graphSampleRate.load(std::memory_order_acquire);
  if (!rateTransitioning &&
      ratePolicy.mode == SampleRateMode::fixed &&
      ratePolicy.enforcement == SampleRateEnforcement::force &&
      graphSampleRate != 0 && graphSampleRate != ratePolicy.fixedRate &&
      rateError.empty()) {
    rateError = "PipeWire graph is " +
                std::to_string(graphSampleRate) +
                " Hz instead of the forced " +
                std::to_string(ratePolicy.fixedRate) + " Hz";
  }
  const auto idleState = runtime.dspIdleState.load();
  const auto presetEntries = runtime.pipeline.presetEntries();
  auto outputConfiguration = OutputConfiguration{};
  auto outputInventory = OutputInventoryResult{};
  auto outputInventoryReady = false;
  auto outputInventoryRevision = std::uint64_t{0};
  auto outputProfileRestoring = false;
  auto outputProfileRestorationError = std::string{};
  auto outputTimings = std::vector<OutputTimingState>{};
  auto outputPeaks = std::vector<float>{};
  auto mixedOutputPeaks = std::vector<float>{};
  {
    auto lock = std::scoped_lock(runtime.outputStateMutex);
    outputConfiguration = runtime.options.outputConfiguration;
    outputPeaks = snapshotOutputPeaks(runtime.outputPeakTelemetry,
        runtime.audioBuffers->outputChannels);
    if (outputConfiguration.mode == OutputMode::multiple)
      mixedOutputPeaks = snapshotOutputPeaks(runtime.mixedOutputPeakTelemetry, runtime.options.channelCount);
    outputInventory = runtime.availableOutputs;
    outputInventoryReady = runtime.outputInventoryReady;
    outputInventoryRevision = runtime.outputInventoryRevision;
    // The PipeWire thread publishes a rollback diagnostic before clearing its active flag.
    // Capture both under the same lock so a completed status carries that diagnostic.
    outputProfileRestoring = runtime.pendingProfileRestoreActive || runtime.profileRestoreDecisionPending;
    outputProfileRestorationError = runtime.pendingProfileRestoreError;
    if (outputInventoryReady && outputInventory.error.empty() && !rateTransitioning && !runtime.previousOutput)
      outputTimings = summarizeOutputTiming(outputConfiguration, outputInventory.outputs, runtime.outputPathSnapshots);
  }
  return {.processingMode = runtime.processingMode,
          .inMemoryPreset = runtime.processingMode == ProcessingMode::preset && runtime.activePreset.empty(),
          .masterBypass = runtime.pipeline.masterBypass(),
          .dspActivity = runtime.pipeline.masterBypass() ? DspActivity::bypassed :
              (runtime.processingMode == ProcessingMode::preset && idleState.activity == DspActivity::bypassed ?
               DspActivity::active : idleState.activity),
          .dspIdlePolicy = idleState.policy,
          .sfzMaxSizeMiB = runtime.options.sfzMaxSizeMiB,
          .activePreset = runtime.activePreset,
          .configurationError = runtime.configurationError,
          .configurationRevision = runtime.configurationRevision.load(
              std::memory_order_acquire),
          .activePluginCount = runtime.pipeline.activePluginCount(),
          .presetEntries = {presetEntries.begin(), presetEntries.end()},
          .dspLatencyFrames = runtime.pipeline.activeLatencyFrames(),
          .overrunFrames = runtime.retiredOverrunFrames + runtime.audioBuffers->ring.overrunFrames(),
          .underrunFrames = runtime.retiredUnderrunFrames + runtime.audioBuffers->ring.underrunFrames(),
          .processingErrors =
              runtime.processingErrors.load(std::memory_order_relaxed),
          .dspProcessedFrames = dspPerformance.processedFrames,
          .dspProcessingNanoseconds = dspPerformance.processingNanoseconds,
          .inputSampleFormat = inputNegotiated ? "F32P" : "",
          .inputSampleRate = inputNegotiated ? inputSampleRate : 0,
          .inputChannelCount =
              inputNegotiated ? streamChannelCount(runtime.options, true) : 0,
          .inputFramesReceived = input.framesReceived,
          .inputLastReceivedUnixMilliseconds =
              input.lastReceivedUnixMilliseconds,
          .configuredRatePolicy = ratePolicy,
          .dspSampleRate = sampleRate,
          .graphSampleRate = graphSampleRate,
          .rateTransitioning = rateTransitioning,
          .rateError = std::move(rateError),
          .configuredDspBackend = configuredBackend,
          .configuredDspSimdVariant = configuredVariant,
          .effectiveDspBackend = effectiveBackend,
          .effectiveDspVariant = effectiveVariant,
          .dspBackendFallback = backendFallback,
          .dspBackendError = std::move(backendError),
          .availableDspBackends = std::move(availableBackends),
          .availableDspVariants = std::move(availableVariants),
          .outputConfiguration = std::move(outputConfiguration),
          .availableOutputs = outputInventory.error.empty() ? std::move(outputInventory.outputs) : std::vector<AvailableOutput>{},
          .availableOutputProfiles = outputInventory.error.empty() ? std::move(outputInventory.profiles) : std::vector<AvailableOutputProfile>{},
          .outputInventoryRevision = outputInventoryRevision,
          .outputInventoryReady = outputInventoryReady,
          .outputInventoryError = outputInventory.error,
          .outputProfileRestoring = outputProfileRestoring,
          .outputProfileRestorationError = outputProfileRestorationError,
          .outputVolumes = outputInventory.error.empty() ? std::move(outputInventory.volumes) : std::vector<OutputVolumeState>{},
          .outputTimings = std::move(outputTimings),
          .outputPeaks = std::move(outputPeaks),
          .mixedOutputPeaks = std::move(mixedOutputPeaks),
          .remoteListener = runtime.remoteEditor ? runtime.remoteEditor->status() : RemoteListenerStatus{}};
}

static ControlMessageResult closeControlResponse(std::string response,
                                                 bool publishStatus) {
  return {.response = std::move(response),
          .connectionMode = ControlConnectionMode::close,
          .publishStatus = publishStatus};
}

struct PresetActivationResult {
  std::vector<ControlWarning> warnings;
  std::string error;
  bool deferred;
};

static cardio::promise<PresetActivationResult> applyPreparedOutput(
    PipeWireRuntime &runtime, std::unique_lock<std::mutex> pipelineLock,
    OutputConfiguration configuration, std::uint64_t expectedRevision,
    std::optional<std::filesystem::path> preset, std::unique_ptr<DspPipeline> prepared,
    std::vector<ControlWarning> warnings, bool profileOwned, bool resumeDsp);

static std::shared_ptr<const DspBackend> activeDspBackend(PipeWireRuntime &runtime) {
  auto lock = std::scoped_lock(runtime.dspBackendStateMutex);
  if (runtime.dspBackendState.effectiveVariant.has_value()) {
    const auto *loaded = runtime.dspBackendState.backends.find(*runtime.dspBackendState.effectiveVariant);
    if (loaded != nullptr) return loaded->backend;
  }
  return {};
}

// The input stream owns the DSP. A blocking invocation waits only on the
// control thread and also completes with an idle or disconnected stream.
// https://docs.pipewire.org/group__pw__data__loop.html
static bool invokeDspOwner(void *context, DspOwner::Task operation, void *data) {
  auto &runtime = *static_cast<PipeWireRuntime *>(context);
  struct Call { DspOwner::Task operation; void *data; };
  auto call = Call{operation, data};
  const auto invoke = [](spa_loop *, bool, std::uint32_t, const void *, std::size_t, void *opaque) -> int {
    auto &job = *static_cast<Call *>(opaque);
    job.operation(job.data);
    return 0;
  };
#if PW_CHECK_VERSION(1, 1, 0)
  auto *loop = runtime.inputStream ? pw_stream_get_data_loop(runtime.inputStream) : nullptr;
  return loop && pw_loop_invoke(loop, invoke, 0, nullptr, 0, true, &call) >= 0;
#else
  auto *loop = pw_context_get_data_loop(runtime.context);
  return loop && pw_data_loop_invoke(loop, invoke, 0, nullptr, 0, true, &call) >= 0;
#endif
}

static cardio::promise<PresetActivationResult> activatePreset(
    PipeWireRuntime &runtime, std::filesystem::path presetPath,
    bool automaticReload, cardio::cancellation cancellation,
    std::shared_ptr<const std::string> recipe = {}) {
  auto pipelineLock =
      std::unique_lock<std::mutex>(runtime.pipelineMutationMutex);
  {
    auto rateLock = std::scoped_lock(runtime.rateStateMutex);
    if (runtime.rateTransitioning) {
      co_return PresetActivationResult{
          .warnings = {},
          .error = automaticReload
                       ? std::string{}
                       : "cannot load a preset during sample-rate transition",
          .deferred = automaticReload,
      };
    }
  }

  if (runtime.outputTransitionActive.load(std::memory_order_acquire))
    co_return PresetActivationResult{{}, automaticReload ? "" : "output transition is pending", automaticReload};
  if (automaticReload && runtime.preparationGeneration.pending())
    co_return PresetActivationResult{{}, {}, true};
  auto backend = activeDspBackend(runtime);
  if (backend == nullptr) {
    const auto error =
        "cannot load a preset without a usable scalar DSP backend";
    if (automaticReload) {
      runtime.configurationError =
          "Automatic preset reload failed: " + std::string(error);
    }
    co_return PresetActivationResult{.warnings = {}, .error = error, .deferred = false};
  }

  const auto preparation = PreparationScope(runtime.preparationGeneration, cancellation);
  const auto build = PipelineBuildOptions{.sampleRate = static_cast<float>(
           runtime.dspSampleRate.load(std::memory_order_acquire)),
       .maxChannels = runtime.options.channelCount,
       .maxFrames = runtime.options.maxFrames,
       .inferChannelsFromPreset = runtime.options.inferChannelsFromPreset};
  auto edit = std::optional<DspPipelineEdit>{};
  if ((recipe || automaticReload) && runtime.processingMode == ProcessingMode::preset)
    edit.emplace(runtime.pipeline);
  pipelineLock.unlock();
  const auto cancel = preparation.ticket.source.get_cancellation();
  auto loaded = PipelineLoadResult{};
  auto updated = false;
  if (edit && co_await edit->prepare(recipe, presetPath, cancel)) {
    pipelineLock.lock();
    if (!runtime.preparationGeneration.current(preparation.ticket)) throw cardio::canceled_exception();
    const auto owner = DspOwner{&runtime, invokeDspOwner, &runtime.preparationGeneration,
                                preparation.ticket.generation};
    updated = edit->commit(runtime.pipeline, owner, cancel);
    if (updated) {
      auto index = std::size_t{};
      for (const auto &entry : runtime.pipeline.presetEntries()) {
        for (const auto &message : entry.diagnostics)
          loaded.warnings.push_back({index, entry.name, message, entry.state});
        ++index;
      }
    } else pipelineLock.unlock();
  }
  edit.reset();
  if (!updated) {
    auto context = defaultPipelineLoadContext(runtime.options.sfzMaxSizeMiB);
    if (recipe)
      loaded = std::move(co_await DspPipeline::buildFromRecipe(recipe, build, std::move(backend), std::move(context), cancel));
    else
      loaded = std::move(co_await loadDspPipelineAsync(presetPath, build, std::move(backend), std::move(context), cancel));
    pipelineLock.lock();
    if (!runtime.preparationGeneration.current(preparation.ticket)) throw cardio::canceled_exception();
  }
  if (!updated && loaded.pipeline == nullptr) {
    if (automaticReload) {
      runtime.configurationError =
          "Automatic preset reload failed: " + loaded.error;
    }
    if (runtime.presetFileMonitor != nullptr && runtime.activePreset == presetPath.string()) {
      auto files = std::vector<std::filesystem::path>(runtime.pipeline.dependencyFiles().begin(),
                                                     runtime.pipeline.dependencyFiles().end());
      for (const auto &file : loaded.dependencyFiles)
        if (std::ranges::find(files, file) == files.end()) files.push_back(file);
      const auto monitorError = runtime.presetFileMonitor->setPaths(presetPath, files);
      if (!monitorError.empty()) runtime.configurationError += "\n" + monitorError;
    }
    co_return PresetActivationResult{.warnings = {},
            .error = std::move(loaded.error),
            .deferred = false};
  }

  if (recipe) {
    for (const auto &warning : loaded.warnings)
      if (warning.state == PresetEntryState::ignored && warning.pluginName != "Just Intonation" &&
          !isHostedPlugin(warning.pluginName))
        co_return PresetActivationResult{{}, warning.pluginName + ": " + warning.reason, false};
  }
  auto warnings = std::vector<ControlWarning>{};
  warnings.reserve(loaded.warnings.size());
  for (auto &warning : loaded.warnings) {
    warnings.push_back({.nodeIndex = warning.nodeIndex,
                        .pluginName = std::move(warning.pluginName),
                        .reason = std::move(warning.reason), .state = warning.state});
  }
  if (!updated && runtime.options.inferChannelsFromPreset &&
      (loaded.pipeline->maxChannels() != runtime.audioBuffers->channels ||
       loaded.pipeline->outputChannelCount() != runtime.audioBuffers->outputChannels)) {
    // A preset-only change can alter the internal bridge width even when no
    // hardware routing changed. Reuse the rollback-capable stream transaction
    // so the callback never sees a pipeline with differently sized buffers.
    auto configuration = runtime.options.outputConfiguration;
    const auto revision = runtime.configurationRevision.load(std::memory_order_acquire);
    auto result = std::move(co_await applyPreparedOutput(runtime, std::move(pipelineLock),
        std::move(configuration), revision, presetPath, std::move(loaded.pipeline),
        std::move(warnings), false, !automaticReload && !recipe));
    if (automaticReload) {
      auto guard = std::scoped_lock(runtime.pipelineMutationMutex);
      if (!result.error.empty()) runtime.configurationError = "Automatic preset reload failed: " + result.error;
      else for (const auto &warning : result.warnings) {
        if (warning.state != PresetEntryState::ignored) continue;
        if (!runtime.configurationError.empty()) runtime.configurationError += "\n";
        runtime.configurationError += "Skipped " + warning.pluginName + ": " + warning.reason;
      }
    }
    co_return result;
  }
  if (!updated) runtime.pipeline.replace(std::move(loaded.pipeline));
  refreshPipeWireDspLatency(runtime);
  if (!automaticReload && !recipe) runtime.pipeline.setMasterBypass(false);
  runtime.processingMode = ProcessingMode::preset;
  if (!updated) runtime.dspIdleState.replaceActivity(DspActivity::active);
  runtime.activePreset = presetPath.string();
  runtime.configurationError.clear();
  runtime.configurationRevision.fetch_add(1, std::memory_order_release);
  runtime.presetReloadPending = false;
  if (automaticReload) {
    for (const auto &warning : warnings) {
      if (warning.state != PresetEntryState::ignored) continue;
      if (!runtime.configurationError.empty()) runtime.configurationError += "\n";
      runtime.configurationError += "Skipped " + warning.pluginName + ": " + warning.reason;
    }
  }
  if (runtime.presetFileMonitor && presetPath.empty()) runtime.presetFileMonitor->clear();
  if (runtime.presetFileMonitor && !presetPath.empty()) {
    const auto monitorError = runtime.presetFileMonitor->setPaths(presetPath, runtime.pipeline.dependencyFiles());
    if (!monitorError.empty()) {
      runtime.configurationError = monitorError;
    }
  }
  co_return PresetActivationResult{.warnings = std::move(warnings), .error = {}, .deferred = false};
}

static cardio::promise<std::string> applyRemoteEdit(PipeWireRuntime &runtime,
    std::shared_ptr<const std::string> recipe, std::optional<bool> bypass, cardio::cancellation cancellation) {
  std::filesystem::path path;
  {
    auto lock = std::scoped_lock(runtime.pipelineMutationMutex);
    if (runtime.outputTransitionActive.load()) co_return "output transition is pending";
    if (bypass.has_value()) {
      if (*bypass != runtime.pipeline.masterBypass()) {
        runtime.pipeline.setMasterBypass(*bypass);
        runtime.dspIdleState.replaceActivity(*bypass || runtime.processingMode == ProcessingMode::bypass ?
            DspActivity::bypassed : DspActivity::active);
        runtime.configurationRevision.fetch_add(1);
        requestControlStatusUpdate(runtime);
      }
      co_return std::string{};
    }
    {
      auto rateLock = std::scoped_lock(runtime.rateStateMutex);
      if (runtime.rateTransitioning) co_return "sample-rate transition is pending";
    }
    cancellation.throw_if_cancellation_requested();
    if (runtime.pipeline.updateParameters(recipe)) {
      runtime.preparationGeneration.invalidate();
      runtime.configurationRevision.fetch_add(1);
      requestControlStatusUpdate(runtime);
      co_return std::string{};
    }
    path = runtime.activePreset;
  }
  auto applied = std::move(co_await activatePreset(runtime, std::move(path), false, cancellation, std::move(recipe)));
  if (applied.error.empty()) requestControlStatusUpdate(runtime);
  co_return std::move(applied.error);
}

static cardio::promise<bool> retryPendingPresetReload(PipeWireRuntime &runtime, cardio::cancellation cancellation) {
  if (!runtime.presetReloadPending) {
    co_return false;
  }
  if (runtime.processingMode != ProcessingMode::preset ||
      runtime.activePreset.empty()) {
    runtime.presetReloadPending = false;
    co_return false;
  }
  const auto activated = std::move(co_await activatePreset(
      runtime, std::filesystem::path(runtime.activePreset), true, cancellation));
  if (activated.deferred) {
    co_return false;
  }
  runtime.presetReloadPending = false;
  co_return true;
}

static cardio::promise<bool> handlePresetFileMonitorEvent(void *userData, cardio::cancellation cancellation) {
  auto &runtime = *static_cast<PipeWireRuntime *>(userData);
  if (runtime.presetFileMonitor == nullptr) {
    co_return false;
  }
  const auto event = runtime.presetFileMonitor->consume();
  if (!event.error.empty()) {
    runtime.configurationError = event.error;
    co_return true;
  }
  if (!event.changed || runtime.processingMode != ProcessingMode::preset ||
      runtime.activePreset.empty()) {
    co_return false;
  }
  const auto activated = std::move(co_await activatePreset(
      runtime, std::filesystem::path(runtime.activePreset), true, cancellation));
  runtime.presetReloadPending = activated.deferred;
  co_return !activated.deferred;
}

static std::string provideControlStatus(void *userData) {
  auto &runtime = *static_cast<PipeWireRuntime *>(userData);
  return makeControlStatusEvent(controlStatus(runtime));
}

static cardio::promise<std::string> maintainControlStatus(void *userData, cardio::cancellation cancellation) {
  auto &runtime = *static_cast<PipeWireRuntime *>(userData);
  try { static_cast<void>(co_await retryPendingPresetReload(runtime, cancellation)); }
  catch (const cardio::canceled_exception &) { cancellation.throw_if_cancellation_requested(); }
  co_return provideControlStatus(userData);
}

static cardio::promise<std::string> requestOutputProfileStage(PipeWireRuntime &runtime,
    std::vector<OutputProfileSelection> selections,
    std::optional<std::uint64_t> expectedInventoryRevision,
    PipeWireRuntime::ProfileRequestAction action) {
  auto lock = std::unique_lock(runtime.profileRequestMutex);
  if (runtime.outputRequestsStopped) co_return "PipeTune daemon stopped";
  runtime.profileRequestSelections = std::move(selections);
  runtime.profileRequestInventoryRevision = expectedInventoryRevision;
  runtime.profileRequestAction = action;
  runtime.profileRequestError.clear();
  runtime.profileRequestCompletion.emplace();
  auto completion = runtime.profileRequestCompletion->get_promise();
  const auto scheduled = pw_loop_signal_event(pw_main_loop_get_loop(runtime.mainLoop), runtime.profileChangeSource);
  if (scheduled < 0) {
    runtime.profileRequestError = systemError("cannot schedule output profile change", scheduled);
    runtime.profileRequestCompletion->try_resolve();
  }
  lock.unlock();
  co_await completion;
  lock.lock();
  runtime.profileRequestCompletion.reset();
  runtime.profileRequestSelections.clear();
  runtime.profileRequestInventoryRevision.reset();
  co_return std::exchange(runtime.profileRequestError, {});
}

static cardio::promise<PresetActivationResult> requestLiveOutputChange(PipeWireRuntime &runtime,
    OutputConfiguration configuration, std::optional<std::uint64_t> expectedRevision,
    std::optional<std::filesystem::path> preset, cardio::cancellation cancellation,
    bool profileOwned = false) {
  const auto validation = validateOutputConfiguration(configuration);
  if (!validation.empty()) co_return PresetActivationResult{{}, validation, false};
  auto pipelineLock = std::unique_lock(runtime.pipelineMutationMutex);
  if (runtime.outputTransitionActive.load(std::memory_order_acquire) && !profileOwned)
    co_return PresetActivationResult{{}, "another output change is already pending", false};
  const auto revision = runtime.configurationRevision.load(std::memory_order_acquire);
  if (expectedRevision && *expectedRevision != revision)
    co_return PresetActivationResult{{}, "configuration changed; refresh output settings before applying them", false};
  expectedRevision = revision;
  {
    auto rateLock = std::scoped_lock(runtime.rateStateMutex);
    if (runtime.rateTransitioning)
      co_return PresetActivationResult{{}, "cannot change output processing during sample-rate transition", false};
  }
  const auto preparation = PreparationScope(runtime.preparationGeneration, cancellation);
  const auto build = PipelineBuildOptions{
      static_cast<float>(runtime.dspSampleRate.load(std::memory_order_acquire)),
      outputDspChannelCount(configuration), runtime.options.maxFrames,
      runtime.options.inferChannelsFromPreset};
  auto prepared = std::unique_ptr<DspPipeline>{};
  auto warnings = std::vector<ControlWarning>{};
  if (preset && preset->empty()) {
    auto created = createBypassDspPipeline(build);
    if (!created.pipeline) co_return PresetActivationResult{{}, std::move(created.error), false};
    prepared = std::move(created.pipeline);
  } else {
    auto backend = activeDspBackend(runtime);
    if (preset && !backend)
      co_return PresetActivationResult{{}, "cannot load a preset without a usable scalar DSP backend", false};
    auto operation = preset ?
        loadDspPipelineAsync(*preset, build, std::move(backend), defaultPipelineLoadContext(runtime.options.sfzMaxSizeMiB),
                             preparation.ticket.source.get_cancellation()) :
        runtime.pipeline.rebuildActiveAsync(build, {}, preparation.ticket.source.get_cancellation());
    pipelineLock.unlock();
    auto loaded = std::move(co_await operation);
    pipelineLock.lock();
    if (!runtime.preparationGeneration.current(preparation.ticket)) throw cardio::canceled_exception();
    if (!loaded.pipeline) co_return PresetActivationResult{{}, std::move(loaded.error), false};
    prepared = std::move(loaded.pipeline);
    for (auto &warning : loaded.warnings)
      warnings.push_back({warning.nodeIndex, std::move(warning.pluginName), std::move(warning.reason), warning.state});
  }
  if (*expectedRevision != runtime.configurationRevision.load(std::memory_order_acquire))
    co_return PresetActivationResult{{}, "configuration changed while preparing outputs; retry the change", false};
  const bool resumeDsp = preset.has_value();
  co_return std::move(co_await applyPreparedOutput(runtime, std::move(pipelineLock),
      std::move(configuration), *expectedRevision, std::move(preset),
      std::move(prepared), std::move(warnings), profileOwned, resumeDsp));
}

static cardio::promise<PresetActivationResult> applyPreparedOutput(
    PipeWireRuntime &runtime, std::unique_lock<std::mutex> pipelineLock,
    OutputConfiguration configuration, std::uint64_t expectedRevision,
    std::optional<std::filesystem::path> preset, std::unique_ptr<DspPipeline> prepared,
    std::vector<ControlWarning> warnings, bool profileOwned, bool resumeDsp) {
  if (expectedRevision != runtime.configurationRevision.load(std::memory_order_acquire))
    co_return PresetActivationResult{{}, "configuration changed while preparing outputs; retry the change", false};
  if (!profileOwned && runtime.outputTransitionActive.load(std::memory_order_acquire))
    co_return PresetActivationResult{{}, "another output change is already pending", false};
  if (!profileOwned) runtime.outputTransitionActive.store(true, std::memory_order_release);
  runtime.resumeDspOnOutputCommit = resumeDsp;
  pipelineLock.unlock();
  auto lock = std::unique_lock(runtime.outputRequestMutex);
  if (runtime.outputRequestsStopped) {
    if (!profileOwned) runtime.outputTransitionActive.store(false, std::memory_order_release);
    co_return PresetActivationResult{{}, "PipeTune daemon stopped", false};
  }
  runtime.requestedOutput = std::move(configuration);
  runtime.requestedOutputRevision = expectedRevision;
  runtime.requestedOutputPreset = preset;
  runtime.requestedOutputPipeline = std::move(prepared);
  runtime.outputRequestCompleted = false;
  runtime.outputRequestError.clear();
  runtime.outputRequestCompletion.emplace();
  auto completion = runtime.outputRequestCompletion->get_promise();
  const auto scheduled = pw_loop_signal_event(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeSource);
  if (scheduled < 0) {
    runtime.outputRequestError = systemError("cannot schedule output change", scheduled);
    runtime.outputRequestCompletion->try_resolve();
  }
  lock.unlock();
  // Once submitted, drain the graph transaction, including rollback, even if
  // this client disconnects. A partially applied graph cannot be abandoned.
  co_await completion;
  lock.lock();
  runtime.requestedOutput.reset();
  runtime.requestedOutputPipeline.reset();
  runtime.requestedOutputPreset.reset();
  runtime.outputRequestCompletion.reset();
  runtime.outputRequestCompleted = false;
  auto error = std::exchange(runtime.outputRequestError, {});
  lock.unlock();
  if (!profileOwned) runtime.outputTransitionActive.store(false, std::memory_order_release);
  if (error.empty() && preset && runtime.presetFileMonitor) {
    auto guard = std::scoped_lock(runtime.pipelineMutationMutex);
    if (preset->empty()) runtime.presetFileMonitor->clear();
    else {
      const auto monitorError = runtime.presetFileMonitor->setPaths(*preset, runtime.pipeline.dependencyFiles());
      if (!monitorError.empty()) runtime.configurationError = monitorError;
    }
  }
  co_return PresetActivationResult{std::move(warnings), std::move(error), false};
}

static cardio::promise<std::string> requestLiveRateChange(
    PipeWireRuntime &runtime, SampleRatePolicy policy, cardio::cancellation cancellation) {
  auto lock = std::unique_lock(runtime.rateRequestMutex);
  if (runtime.rateRequestPending) co_return "another sample-rate request is already pending";
  runtime.rateRequestPending = true;
  runtime.rateRequestCompleted = false;
  runtime.pendingRatePolicy = policy;
  runtime.rateRequestCancellation = cancellation;
  runtime.rateRequestError.clear();
  runtime.rateRequestCompletion.emplace();
  auto completion = runtime.rateRequestCompletion->get_promise();
  const auto scheduled = pw_loop_signal_event(pw_main_loop_get_loop(runtime.mainLoop), runtime.rateChangeSource);
  if (scheduled < 0) {
    runtime.rateRequestError = systemError("cannot schedule PipeWire rate change", scheduled);
    runtime.rateRequestCompletion->try_resolve();
  }
  lock.unlock();
  co_await completion;
  lock.lock();
  auto error = std::move(runtime.rateRequestError);
  runtime.rateRequestPending = false;
  runtime.rateRequestCompleted = false;
  runtime.rateRequestCompletion.reset();
  co_return error;
}

static cardio::promise<ControlMessageResult> handleControlRequest(std::string_view message,
                                                 void *userData, cardio::cancellation cancellation) {
  try {
  auto &runtime = *static_cast<PipeWireRuntime *>(userData);
  const auto request = parseControlRequest(message);
  if (!request.error.empty()) {
    co_return closeControlResponse(makeControlErrorResponse(request.error), false);
  }
  if (request.request.command == ControlCommand::remote) {
    if (!runtime.remoteEditor) {
      runtime.remoteEditor = std::make_unique<RemoteServer>(
          [&runtime] {
            auto lock = std::scoped_lock(runtime.pipelineMutationMutex);
            return RemotePipelineSnapshot{runtime.pipeline.recipe(), runtime.pipeline.masterBypass()};
          }, [&runtime](auto recipe, auto bypass, auto cancel) {
            return applyRemoteEdit(runtime, std::move(recipe), bypass, cancel);
          }, [&runtime] { requestControlStatusUpdate(runtime); });
    }
    const auto result = runtime.remoteEditor->configure(request.request.remote);
    if (!result.error.empty()) co_return closeControlResponse(makeControlErrorResponse(result.error), false);
    co_return closeControlResponse(makeControlSuccessResponse(controlStatus(runtime), {}, result.link),
                                  request.request.remote.operation != "link");
  }
  if (request.request.command == ControlCommand::subscribe) {
    co_return ControlMessageResult{.response = provideControlStatus(&runtime),
            .connectionMode = ControlConnectionMode::subscribe,
            .publishStatus = false};
  }
  if (request.request.command == ControlCommand::status) {
    co_return closeControlResponse(
        makeControlSuccessResponse(controlStatus(runtime), {}), false);
  }
  if (runtime.outputTransitionActive.load(std::memory_order_acquire))
    co_return closeControlResponse(makeControlErrorResponse("cannot change DSP configuration during output transition"), false);
  auto warnings = std::vector<ControlWarning>{};
  if (request.request.command == ControlCommand::setOutput) {
    if (!request.request.outputProfileSelections.empty()) {
      auto expected = false;
      if (!runtime.outputTransitionActive.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
        co_return closeControlResponse(makeControlErrorResponse("another output change is already pending"), false);
      struct TransitionGuard {
        std::atomic<bool> &active;
        ~TransitionGuard() { active.store(false, std::memory_order_release); }
      } guard{runtime.outputTransitionActive};
      const auto revision = runtime.configurationRevision.load(std::memory_order_acquire);
      const auto previousStatus = controlStatus(runtime);
      if (request.request.expectedRevision && *request.request.expectedRevision != revision)
        co_return closeControlResponse(makeControlErrorResponse(
            "configuration changed; refresh output settings before applying them"), false);
      const auto validation = validateOutputConfiguration(request.request.outputConfiguration);
      if (!validation.empty()) co_return closeControlResponse(makeControlErrorResponse(validation), false);
      for (const auto &output : request.request.outputConfiguration.outputs) {
        if (!output.profileIntent) continue;
        const auto selected = std::find_if(request.request.outputProfileSelections.begin(),
            request.request.outputProfileSelections.end(), [&](const auto &selection) {
              return selection.card == output.profileIntent->card;
            });
        if (selected != request.request.outputProfileSelections.end() &&
            selected->outputKey != output.profileIntent->outputKey)
          co_return closeControlResponse(makeControlErrorResponse(
              "the selected output profile does not match the saved output intent"), false);
      }
      auto profileError = std::move(co_await requestOutputProfileStage(runtime,
          request.request.outputProfileSelections, request.request.expectedOutputInventoryRevision,
          PipeWireRuntime::ProfileRequestAction::apply));
      if (!profileError.empty())
        co_return closeControlResponse(makeControlErrorResponse(profileError), true);
      // A profile can expose a different Node name or channel layout than its
      // inactive advertisement. Require the caller to confirm observed outputs.
      if (request.request.outputConfiguration.mode == OutputMode::multiple) {
        auto availableOutputs = std::vector<AvailableOutput>{};
        {
          auto lock = std::scoped_lock(runtime.outputStateMutex);
          availableOutputs = runtime.availableOutputs.outputs;
        }
        const auto resolved = resolveConfiguredOutputs(request.request.outputConfiguration,
            availableOutputs);
        for (auto index = std::size_t{0}; index < resolved.size(); ++index) {
          const auto &output = request.request.outputConfiguration.outputs[index];
          if (!output.enabled || !output.profileIntent) continue;
          const auto selected = std::any_of(request.request.outputProfileSelections.begin(),
              request.request.outputProfileSelections.end(), [&](const auto &selection) {
                return selection.card == output.profileIntent->card;
              });
          if (selected && resolved[index].state != OutputConnectionState::connected) {
            profileError = "the selected output layout differs from its observed profile; refresh and confirm the output assignment";
            break;
          }
        }
      }
      auto changed = PresetActivationResult{};
      if (profileError.empty()) {
        try {
          changed = std::move(co_await requestLiveOutputChange(runtime, request.request.outputConfiguration,
              request.request.expectedRevision, request.request.outputPreset, cancellation, true));
          profileError = changed.error;
        } catch (const std::exception &exception) {
          profileError = std::string("output preparation stopped after changing a card profile: ") + exception.what();
        } catch (...) {
          profileError = "output preparation stopped after changing a card profile";
        }
      }
      if (!profileError.empty()) {
        const auto restored = std::move(co_await requestOutputProfileStage(runtime, {}, {},
            PipeWireRuntime::ProfileRequestAction::rollback));
        if (!restored.empty()) profileError += "; " + restored;
        co_return closeControlResponse(makeControlErrorResponse(profileError), true);
      }
      auto verified = std::move(co_await requestOutputProfileStage(runtime, {}, {},
          PipeWireRuntime::ProfileRequestAction::verify));
      if (verified.empty())
        verified = std::move(co_await requestOutputProfileStage(runtime, {}, {},
            PipeWireRuntime::ProfileRequestAction::finalize));
      if (!verified.empty()) {
        profileError = verified;
        const auto restored = std::move(co_await requestOutputProfileStage(runtime, {}, {},
            PipeWireRuntime::ProfileRequestAction::rollback));
        if (!restored.empty()) profileError += "; " + restored;
        const auto previousPreset = previousStatus.processingMode == ProcessingMode::bypass ?
            std::filesystem::path{} : std::filesystem::path(previousStatus.activePreset);
        try {
          const auto reverted = std::move(co_await requestLiveOutputChange(runtime,
              previousStatus.outputConfiguration, {}, previousPreset, cardio::cancellation{}, true));
          if (!reverted.error.empty()) profileError += "; cannot restore previous output configuration: " + reverted.error;
        } catch (const std::exception &exception) {
          profileError += "; cannot restore previous output configuration: " + std::string(exception.what());
        } catch (...) {
          profileError += "; cannot restore previous output configuration";
        }
        co_return closeControlResponse(makeControlErrorResponse(profileError), true);
      }
      if (runtime.configurationRevision.load(std::memory_order_acquire) == revision)
        runtime.configurationRevision.fetch_add(1, std::memory_order_release);
      setPendingProfileRestoreError(runtime, {});
      co_return closeControlResponse(makeControlSuccessResponse(controlStatus(runtime), changed.warnings), true);
    }
    const auto changed = std::move(co_await requestLiveOutputChange(runtime, request.request.outputConfiguration,
        request.request.expectedRevision, request.request.outputPreset, cancellation));
    if (!changed.error.empty()) co_return closeControlResponse(makeControlErrorResponse(changed.error), true);
    setPendingProfileRestoreError(runtime, {});
    co_return closeControlResponse(makeControlSuccessResponse(controlStatus(runtime), changed.warnings), true);
  }
  if (request.request.command == ControlCommand::setRate) {
    const auto error =
        std::move(co_await requestLiveRateChange(runtime, request.request.ratePolicy, cancellation));
    if (!error.empty()) {
      co_return closeControlResponse(makeControlErrorResponse(error), false);
    }
    static_cast<void>(co_await retryPendingPresetReload(runtime, cancellation));
    co_return closeControlResponse(
        makeControlSuccessResponse(controlStatus(runtime), warnings), true);
  }
  if (request.request.command == ControlCommand::setDspBackend) {
    auto switched = DspBackendSwitchResult{};
    {
      auto pipelineLock = std::unique_lock(runtime.pipelineMutationMutex);
      auto rateTransitioning = false;
      {
        auto rateLock = std::scoped_lock(runtime.rateStateMutex);
        rateTransitioning = runtime.rateTransitioning;
      }
      auto backendLock = std::unique_lock(runtime.dspBackendStateMutex);
      auto plan = planDspBackendSwitch(runtime.dspBackendState, request.request.dspBackend,
                                       request.request.dspSimdVariant, rateTransitioning);
      if (!plan.error.empty()) co_return closeControlResponse(makeControlErrorResponse(plan.error), false);
      const auto preparation = PreparationScope(runtime.preparationGeneration, cancellation);
      auto warnings = std::vector<PipelineWarning>{};
      if (plan.rebuild && runtime.pipeline.backendKind().has_value()) {
        auto operation = runtime.pipeline.rebuildActiveAsync(
            {static_cast<float>(runtime.dspSampleRate.load(std::memory_order_acquire)),
             runtime.options.channelCount, runtime.options.maxFrames, runtime.options.inferChannelsFromPreset},
            plan.backend, preparation.ticket.source.get_cancellation());
        backendLock.unlock();
        pipelineLock.unlock();
        auto rebuilt = std::move(co_await operation);
        pipelineLock.lock();
        backendLock.lock();
        if (!runtime.preparationGeneration.current(preparation.ticket)) throw cardio::canceled_exception();
        if (!rebuilt.pipeline) co_return closeControlResponse(makeControlErrorResponse(rebuilt.error), false);
        warnings = std::move(rebuilt.warnings);
        runtime.pipeline.replace(std::move(rebuilt.pipeline));
      }
      runtime.dspBackendState = std::move(plan.state);
      switched = {plan.changed, std::move(warnings), {}};
    }
    if (!switched.error.empty()) {
      co_return closeControlResponse(makeControlErrorResponse(switched.error),
                                  false);
    }
    if (switched.changed) {
      refreshPipeWireDspLatency(runtime);
      runtime.dspIdleState.replaceActivity(
          runtime.processingMode == ProcessingMode::preset
              ? DspActivity::active
              : DspActivity::bypassed);
      runtime.configurationRevision.fetch_add(1,
                                              std::memory_order_release);
    }
    for (auto &warning : switched.warnings) {
      warnings.push_back({.nodeIndex = warning.nodeIndex,
                          .pluginName = std::move(warning.pluginName),
                          .reason = std::move(warning.reason), .state = warning.state});
    }
    co_return closeControlResponse(
        makeControlSuccessResponse(controlStatus(runtime), warnings),
        switched.changed);
  }
  if (request.request.command == ControlCommand::setDspIdle) {
    const auto changed = runtime.dspIdleState.replacePolicy(
        request.request.dspIdlePolicy,
        runtime.processingMode == ProcessingMode::preset
            ? DspActivity::active
            : DspActivity::bypassed);
    if (changed) {
      runtime.configurationRevision.fetch_add(1,
                                              std::memory_order_release);
    }
    co_return closeControlResponse(
        makeControlSuccessResponse(controlStatus(runtime), warnings),
        changed);
  }
  if (request.request.command == ControlCommand::bypass) {
    auto pipelineLock =
        std::unique_lock<std::mutex>(runtime.pipelineMutationMutex);
    if (runtime.options.inferChannelsFromPreset &&
        (runtime.audioBuffers->channels != 2 || runtime.audioBuffers->outputChannels != 2)) {
      auto configuration = runtime.options.outputConfiguration;
      const auto revision = runtime.configurationRevision.load(std::memory_order_acquire);
      pipelineLock.unlock();
      auto result = std::move(co_await requestLiveOutputChange(runtime, std::move(configuration),
          revision, std::filesystem::path{}, cancellation));
      if (!result.error.empty())
        co_return closeControlResponse(makeControlErrorResponse(result.error), false);
      co_return closeControlResponse(makeControlSuccessResponse(controlStatus(runtime), result.warnings), true);
    }
    {
      auto rateLock = std::scoped_lock(runtime.rateStateMutex);
      if (runtime.rateTransitioning) {
        co_return closeControlResponse(
            makeControlErrorResponse(
                "cannot change DSP mode during sample-rate transition"),
            false);
      }
    }
    runtime.preparationGeneration.invalidate();
    auto created = createBypassDspPipeline(
        {.sampleRate = static_cast<float>(
             runtime.dspSampleRate.load(std::memory_order_acquire)),
         .maxChannels = runtime.options.channelCount,
         .maxFrames = runtime.options.maxFrames,
         .inferChannelsFromPreset = runtime.options.inferChannelsFromPreset});
    if (created.pipeline == nullptr) {
      co_return closeControlResponse(makeControlErrorResponse(created.error),
                                  false);
    }
    runtime.pipeline.replace(std::move(created.pipeline));
    refreshPipeWireDspLatency(runtime);
    runtime.pipeline.setMasterBypass(false);
    runtime.processingMode = ProcessingMode::bypass;
    runtime.dspIdleState.replaceActivity(DspActivity::bypassed);
    runtime.activePreset.clear();
    runtime.configurationError.clear();
    runtime.presetReloadPending = false;
    if (runtime.presetFileMonitor != nullptr) {
      runtime.presetFileMonitor->clear();
    }
    runtime.configurationRevision.fetch_add(1,
                                            std::memory_order_release);
    pipelineLock.unlock();
    co_return closeControlResponse(
        makeControlSuccessResponse(controlStatus(runtime), warnings), true);
  }
  if (request.request.command == ControlCommand::loadPreset) {
    auto activated =
        std::move(co_await activatePreset(runtime, request.request.presetPath, false, cancellation));
    if (!activated.error.empty()) {
      co_return closeControlResponse(
          makeControlErrorResponse(activated.error), false);
    }
    warnings = std::move(activated.warnings);
    co_return closeControlResponse(
        makeControlSuccessResponse(controlStatus(runtime), warnings), true);
  }
  co_return closeControlResponse(
      makeControlSuccessResponse(controlStatus(runtime), warnings), false);
  } catch (const cardio::canceled_exception &) {
    co_return closeControlResponse(makeControlErrorResponse("pipeline preparation was superseded or canceled"), false);
  }
}

static void rateChangeRequested(void *data, std::uint64_t) {
  auto &runtime = *static_cast<PipeWireRuntime *>(data);
  auto requested = SampleRatePolicy{};
  {
    auto lock = std::scoped_lock(runtime.rateRequestMutex);
    if (!runtime.rateRequestPending || runtime.rateRequestCompleted) {
      return;
    }
    requested = runtime.pendingRatePolicy;
  }
  if (!sampleRatePolicyIsValid(requested)) {
    completePendingRateRequest(runtime, "sample-rate policy is invalid");
    return;
  }
  auto previous = SampleRatePolicy{};
  auto unchanged = false;
  auto configurationChanged = false;
  const auto currentRate =
      runtime.dspSampleRate.load(std::memory_order_acquire);
  {
    auto lock = std::scoped_lock(runtime.rateStateMutex);
    previous = runtime.configuredRatePolicy;
    if (requested == previous &&
        (requested.mode != SampleRateMode::automatic ||
         runtime.inputStreamSampleRate.load(std::memory_order_acquire) == 0 ||
         runtime.inputStreamSampleRate.load(std::memory_order_acquire) == currentRate)) {
      runtime.rateError.clear();
      unchanged = true;
    } else {
      runtime.configuredRatePolicy = requested;
      runtime.rateError.clear();
      runtime.rateTransitioning = true;
      configurationChanged = true;
    }
  }
  if (configurationChanged) {
    runtime.configurationRevision.fetch_add(1,
                                            std::memory_order_release);
  }
  if (unchanged) {
    completePendingRateRequest(runtime, {});
    requestControlStatusUpdate(runtime);
    return;
  }

  auto pipelineLock =
      std::unique_lock<std::mutex>(runtime.pipelineMutationMutex);
  if (requested.mode == SampleRateMode::fixed &&
      requested.fixedRate != currentRate) {
    const auto error = replacePipelineAtRate(runtime,
        {.sampleRate = static_cast<float>(requested.fixedRate),
         .maxChannels = runtime.options.channelCount,
         .maxFrames = runtime.options.maxFrames,
         .inferChannelsFromPreset = runtime.options.inferChannelsFromPreset}, pipelineLock);
    if (!error.empty()) {
      {
        auto lock = std::scoped_lock(runtime.rateStateMutex);
        runtime.configuredRatePolicy = previous;
        runtime.rateTransitioning = false;
        runtime.rateError = error;
      }
      runtime.configurationRevision.fetch_add(1,
                                              std::memory_order_release);
      completePendingRateRequest(runtime, error);
      requestControlStatusUpdate(runtime);
      return;
    }
    refreshPipeWireDspLatency(runtime);
    runtime.dspIdleState.replaceActivity(
        runtime.processingMode == ProcessingMode::preset
            ? DspActivity::active
            : DspActivity::bypassed);
    runtime.dspSampleRate.store(requested.fixedRate,
                                std::memory_order_release);
    runtime.processedInputFrames = 0;
  }

  destroyAudioStreams(runtime);
  runtime.silenceNextRateBridge = true;
  const auto streamError = createAudioStreams(runtime);
  if (!streamError.empty()) {
    {
      auto lock = std::scoped_lock(runtime.rateStateMutex);
      runtime.rateTransitioning = false;
      runtime.rateError = streamError;
    }
    completePendingRateRequest(runtime, streamError);
    failRuntime(runtime, streamError);
  }
}

static bool createControlServer(PipeWireRuntime &runtime) {
  if (runtime.options.controlSocketPath.empty()) {
    return true;
  }
  auto monitored = createActivePresetFileMonitor(
      std::filesystem::path(runtime.activePreset));
  if (monitored.monitor == nullptr) {
    failRuntime(runtime,
                "cannot start active preset monitoring: " +
                    monitored.error);
    return false;
  }
  runtime.presetFileMonitor = std::move(monitored.monitor);
  if (!runtime.activePreset.empty()) {
    const auto error = runtime.presetFileMonitor->setPaths(runtime.activePreset, runtime.pipeline.dependencyFiles());
    if (!error.empty()) { failRuntime(runtime, error); return false; }
  }
  auto started = startControlServer(
      runtime.options.controlSocketPath,
      {.handler = nullptr,
       .statusProvider = nullptr,
       .userData = &runtime,
       .eventDescriptor = runtime.presetFileMonitor->descriptor(),
       .eventHandler = nullptr,
       .asyncHandler = handleControlRequest,
       .asyncEventHandler = handlePresetFileMonitorEvent,
       .asyncStatusProvider = maintainControlStatus,
       .onPublication = [](void *data) {
         const auto &editor = static_cast<PipeWireRuntime *>(data)->remoteEditor;
         if (editor) editor->changed();
       },
       .hasSubscribers = [](void *data) {
         const auto &editor = static_cast<PipeWireRuntime *>(data)->remoteEditor;
         return editor && editor->hasPeers();
       },
       .onShutdown = [](void *data) -> cardio::promise<void> {
         auto &editor = static_cast<PipeWireRuntime *>(data)->remoteEditor;
         if (editor) { co_await editor->shutdown(); editor.reset(); }
       }});
  if (started.server == nullptr) {
    runtime.presetFileMonitor.reset();
    failRuntime(runtime,
                "cannot start PipeTune control server: " + started.error);
    return false;
  }
  runtime.controlServer = std::move(started.server);
  return true;
}

static bool createMainLoop(PipeWireRuntime &runtime) {
  runtime.mainLoop = pw_main_loop_new(nullptr);
  if (runtime.mainLoop == nullptr) {
    failRuntime(runtime, systemError("cannot create PipeWire main loop", -errno));
    return false;
  }
  runtime.rateChangeSource =
      pw_loop_add_event(pw_main_loop_get_loop(runtime.mainLoop),
                        rateChangeRequested, &runtime);
  if (runtime.rateChangeSource == nullptr) {
    failRuntime(runtime,
                systemError("cannot create PipeWire rate-change event", -errno));
    return false;
  }
  runtime.latencyUpdateSource =
      pw_loop_add_event(pw_main_loop_get_loop(runtime.mainLoop),
                        latencyUpdateRequested, &runtime);
  if (runtime.latencyUpdateSource == nullptr) {
    failRuntime(runtime,
                systemError("cannot create PipeWire latency event", -errno));
    return false;
  }
  runtime.outputGraphSource = pw_loop_add_event(pw_main_loop_get_loop(runtime.mainLoop), applyOutputInventory, &runtime);
  runtime.outputChangeSource = pw_loop_add_event(pw_main_loop_get_loop(runtime.mainLoop), outputChangeRequested, &runtime);
  runtime.profileChangeSource = pw_loop_add_event(pw_main_loop_get_loop(runtime.mainLoop), profileChangeRequested, &runtime);
  runtime.outputChangeTimer = pw_loop_add_timer(pw_main_loop_get_loop(runtime.mainLoop), [](void *data, std::uint64_t) {
    auto &runtime = *static_cast<PipeWireRuntime *>(data);
    if (runtime.profileTransition.phase == PipeWireRuntime::ProfilePhase::settling) {
      auto &transition = runtime.profileTransition;
      auto error = verifyAppliedProfiles(runtime);
      if (error.empty()) {
        transition.phase = PipeWireRuntime::ProfilePhase::prepared;
        stopProfileDeadline(runtime);
        completeProfileRequest(runtime, {});
        requestControlStatusUpdate(runtime);
      } else if (verifyAppliedProfileOutputs(runtime).empty() &&
          transition.inputSettleAttempts < 2) {
        ++transition.inputSettleAttempts;
        for (const auto &input : transition.previousInputs) {
          if (!cardIsPresent(runtime, input.card)) continue;
          error = restorePipeWireInputRoutes(*runtime.outputInventory, input.card, input.routes);
          if (!error.empty()) break;
        }
        if (error.empty()) {
          auto settle = timespec{.tv_sec = 0, .tv_nsec = 300000000};
          auto interval = timespec{};
          const auto armed = pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeTimer,
              &settle, &interval, false);
          if (armed < 0) {
            beginProfileRestoration(runtime, systemError("cannot arm input-settle check", armed));
            advanceProfileTransition(runtime);
          }
        } else {
          beginProfileRestoration(runtime, "cannot preserve input settings while settling: " + error);
          advanceProfileTransition(runtime);
        }
      } else {
        beginProfileRestoration(runtime, std::move(error));
        advanceProfileTransition(runtime);
      }
    } else if (runtime.profileTransition.phase == PipeWireRuntime::ProfilePhase::applying) {
      beginProfileRestoration(runtime, "timed out while applying output profiles");
      advanceProfileTransition(runtime);
    } else if (runtime.profileTransition.phase == PipeWireRuntime::ProfilePhase::restoring) {
      runtime.profileTransition.failure += "; timed out while restoring output profiles";
      finishProfileRestoration(runtime);
    } else if (runtime.pendingProfileRestoreActive) {
      if (runtime.pendingProfileSettling) {
        const auto requested = runtime.requestedProfileRestorations.front();
        const auto *active = activeCardProfile(runtime, requested.first);
        if (active != nullptr && active->cardProfileName == requested.second) {
          const auto expected = pipeWireOutputProfileNodeCount(*runtime.outputInventory,
              {.card = requested.first, .cardProfileName = requested.second,
               .outputKey = active->outputKey, .allowMissingForRestore = true});
          const auto live = static_cast<std::size_t>(std::count_if(runtime.availableOutputs.outputs.begin(), runtime.availableOutputs.outputs.end(),
              [&](const auto &output) { return outputBelongsToCard(output, requested.first); }));
          const auto fresh = static_cast<std::size_t>(std::count_if(runtime.availableOutputs.outputs.begin(), runtime.availableOutputs.outputs.end(),
              [&](const auto &output) {
                return outputBelongsToCard(output, requested.first) && !output.device.channelPositions.empty() &&
                    std::find(runtime.pendingProfileOldNodeSerials.begin(), runtime.pendingProfileOldNodeSerials.end(),
                        output.nodeSerial) == runtime.pendingProfileOldNodeSerials.end();
              }));
          const auto nodesReady = expected ?
              (*expected == 0 ? live == 0 : live == *expected && fresh == *expected) :
              (active->outputKey.empty() ? live == 0 : fresh > 0);
          const auto inputReady = pipeWireInputRoutes(*runtime.outputInventory, requested.first) ==
              runtime.pendingProfileInputRoutes;
          if (!nodesReady || !inputReady) {
            runtime.pendingProfileRollback = true;
            runtime.profileTransition = {};
            runtime.profileTransition.previous.push_back(runtime.pendingPreviousProfile);
            runtime.profileTransition.previousInputs.push_back({requested.first, runtime.pendingProfileInputRoutes});
            beginProfileRestoration(runtime, inputReady ?
                "output Nodes changed while settling the saved output profile" :
                "input settings changed while settling the saved output profile");
            advanceProfileTransition(runtime);
            return;
          }
          runtime.pendingProfileRestorations.erase(std::remove_if(runtime.pendingProfileRestorations.begin(),
              runtime.pendingProfileRestorations.end(), [&](const auto &item) { return item.card == requested.first; }),
              runtime.pendingProfileRestorations.end());
          setPendingProfileRestoreError(runtime, {});
        } else if (advancePendingProfileRestorations(runtime)) return;
      } else {
        const auto requested = runtime.requestedProfileRestorations.front();
        const auto *active = activeCardProfile(runtime, requested.first);
        auto failure = std::string("timed out while restoring the saved output profile");
        if (active != nullptr && active->cardProfileName == requested.second &&
            runtime.pendingInputRestoreScheduled) {
          if (runtime.pendingInputRestoreAttempts < 3) {
            ++runtime.pendingInputRestoreAttempts;
            const auto error = restorePipeWireInputRoutes(*runtime.outputInventory, requested.first,
                runtime.pendingProfileInputRoutes);
            if (error.empty()) {
              auto settle = timespec{.tv_sec = 0, .tv_nsec = 300000000};
              auto interval = timespec{};
              const auto armed = pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop),
                  runtime.outputChangeTimer, &settle, &interval, false);
              if (armed >= 0) {
                advancePendingProfileRestorations(runtime);
                return;
              }
              failure = systemError("cannot arm pending input-settle check", armed);
            } else failure = "cannot preserve input settings during profile restoration: " + error;
          } else failure = "input settings did not settle while restoring the saved output profile";
        }
        if (runtime.pendingProfileRetryCount < 2 && active != nullptr &&
            active->cardProfileName != requested.second) {
          auto retry = OutputProfileSelection{.card = requested.first, .cardProfileName = requested.second,
              .outputKey = {}, .allowMissingForRestore = true};
          runtime.pendingProfileOldNodeSerials.clear();
          for (const auto &output : runtime.availableOutputs.outputs)
            if (outputBelongsToCard(output, requested.first))
              runtime.pendingProfileOldNodeSerials.push_back(output.nodeSerial);
          const auto error = setPipeWireOutputProfile(*runtime.outputInventory, retry);
          if (error.empty()) {
            ++runtime.pendingProfileRetryCount;
            runtime.pendingProfileTargetObserved = false;
            runtime.pendingInputRestoreScheduled = false;
            runtime.pendingInputRestoreAttempts = 0;
            auto delay = timespec{.tv_sec = kReadinessTimeoutSeconds, .tv_nsec = 0};
            auto interval = timespec{};
            pw_loop_update_timer(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputChangeTimer,
                &delay, &interval, false);
            return;
          }
        }
        runtime.pendingProfileRollback = true;
        runtime.profileTransition = {};
        runtime.profileTransition.previous.push_back(runtime.pendingPreviousProfile);
        runtime.profileTransition.previousInputs.push_back({runtime.pendingPreviousProfile.card,
            runtime.pendingProfileInputRoutes});
        beginProfileRestoration(runtime, std::move(failure));
        advanceProfileTransition(runtime);
        return;
      }
      runtime.pendingProfileRestoreActive = false;
      runtime.pendingProfileSettling = false;
      runtime.pendingProfileTargetObserved = false;
      runtime.pendingProfileRetryCount = 0;
      runtime.requestedProfileRestorations.clear();
      runtime.pendingProfileOldNodeSerials.clear();
      runtime.pendingProfileInputRoutes.clear();
      runtime.pendingInputRestoreScheduled = false;
      runtime.pendingInputRestoreAttempts = 0;
      runtime.outputTransitionActive.store(false, std::memory_order_release);
      stopProfileDeadline(runtime);
      if (runtime.options.outputConfiguration.mode == OutputMode::multiple)
        pw_loop_signal_event(pw_main_loop_get_loop(runtime.mainLoop), runtime.outputGraphSource);
      requestControlStatusUpdate(runtime);
    } else failRuntime(runtime, "timed out while negotiating output configuration");
  }, &runtime);
  if (runtime.outputGraphSource == nullptr || runtime.outputChangeSource == nullptr ||
      runtime.profileChangeSource == nullptr || runtime.outputChangeTimer == nullptr) {
    failRuntime(runtime, systemError("cannot create output configuration events", -errno));
    return false;
  }
  return true;
}

static bool createAudioClient(PipeWireRuntime &runtime) {
  runtime.inputEvents.version = PW_VERSION_STREAM_EVENTS;
  runtime.inputEvents.state_changed = streamStateChanged;
  runtime.inputEvents.param_changed = streamParameterChanged;
  runtime.inputEvents.process = inputProcess;
  runtime.outputEvents.version = PW_VERSION_STREAM_EVENTS;
  runtime.outputEvents.state_changed = streamStateChanged;
  runtime.outputEvents.param_changed = streamParameterChanged;
  runtime.outputEvents.process = outputProcess;

  runtime.context = pw_context_new(
      pw_main_loop_get_loop(runtime.mainLoop),
      pw_properties_new(PW_KEY_APP_NAME, "PipeTune", PW_KEY_APP_PROCESS_BINARY, "pipetune", nullptr), 0);
  if (runtime.context == nullptr) {
    failRuntime(runtime, systemError("cannot create PipeWire context", -errno));
    return false;
  }
  runtime.core = pw_context_connect(runtime.context, nullptr, 0);
  if (runtime.core == nullptr) {
    failRuntime(runtime, systemError("cannot connect to PipeWire core", -errno));
    return false;
  }
  runtime.outputInventory = observePipeWireOutputs(runtime.core, outputInventoryChanged, &runtime);
  if (runtime.outputInventory == nullptr) {
    failRuntime(runtime, "cannot observe audio outputs");
    return false;
  }
  if (usesDistribution(runtime.options)) return true;
  const auto error = createAudioStreams(runtime);
  if (!error.empty()) {
    failRuntime(runtime, error);
    return false;
  }
  return true;
}

static void readinessTimedOut(void *data, std::uint64_t) {
  auto &runtime = *static_cast<PipeWireRuntime *>(data);
  failRuntime(runtime,
              "timed out while waiting for PipeWire filter negotiation");
}

static void interrupted(void *data, int) {
  completeRuntime(*static_cast<PipeWireRuntime *>(data));
}

std::string blockPipeWireTerminationSignals() {
  auto signals = sigset_t{};
  sigemptyset(&signals);
  sigaddset(&signals, SIGINT);
  sigaddset(&signals, SIGTERM);
  const auto status = pthread_sigmask(SIG_BLOCK, &signals, nullptr);
  return status == 0 ? std::string{} : systemError("cannot reserve PipeWire termination signals", -status);
}

static bool configureCompletionSources(PipeWireRuntime &runtime) {
  auto *loop = pw_main_loop_get_loop(runtime.mainLoop);
  if (runtime.mode == PipeWireRunMode::untilReady) {
    runtime.timeoutSource = pw_loop_add_timer(loop, readinessTimedOut, &runtime);
    if (runtime.timeoutSource == nullptr) {
      failRuntime(runtime, systemError("cannot create readiness timer", -errno));
      return false;
    }
    auto delay = timespec{.tv_sec = kReadinessTimeoutSeconds, .tv_nsec = 0};
    auto interval = timespec{.tv_sec = 0, .tv_nsec = 0};
    const auto result = pw_loop_update_timer(
        loop, runtime.timeoutSource, &delay, &interval, false);
    if (result < 0) {
      failRuntime(runtime, systemError("cannot arm readiness timer", result));
      return false;
    }
    return true;
  }
  runtime.interruptSource =
      pw_loop_add_signal(loop, SIGINT, interrupted, &runtime);
  runtime.terminateSource =
      pw_loop_add_signal(loop, SIGTERM, interrupted, &runtime);
  if (runtime.interruptSource == nullptr || runtime.terminateSource == nullptr) {
    failRuntime(runtime,
                systemError("cannot install PipeWire signal handlers", -errno));
    return false;
  }
  runtime.outputPeakSource = pw_loop_add_timer(loop, outputPeaksTimedOut,
                                                &runtime);
  if (runtime.outputPeakSource == nullptr) {
    failRuntime(runtime, systemError("cannot create output peak timer", -errno));
    return false;
  }
  auto interval = timespec{.tv_sec = 0, .tv_nsec = 100'000'000};
  if (const auto result = pw_loop_update_timer(loop, runtime.outputPeakSource,
                                                &interval, &interval, false);
      result < 0) {
    failRuntime(runtime, systemError("cannot arm output peak timer", result));
    return false;
  }
  return true;
}

static std::string validateOptions(const DspPipeline &pipeline,
                                   const PipeWirePipelineOptions &options) {
  if (options.filterName.empty() ||
      options.filterName.find('\0') != std::string::npos) {
    return "PipeWire filter name must not be empty or contain NUL";
  }
  if (options.filterDescription.empty() ||
      options.filterDescription.find('\0') != std::string::npos) {
    return "PipeWire filter description must not be empty or contain NUL";
  }
  if (options.initialPresetPath.string().find('\0') != std::string::npos ||
      options.controlSocketPath.string().find('\0') != std::string::npos) {
    return "preset and control socket paths must not contain NUL";
  }
  if (!isSelectableSampleRate(options.dspSampleRate)) {
    return "DSP sample rate must be 44100, 48000, 96000, 192000, or 384000 Hz";
  }
  if (!sampleRatePolicyIsValid(options.ratePolicy)) {
    return "sample-rate policy is invalid";
  }
  if (!sfzMaxSizeMiBIsValid(options.sfzMaxSizeMiB)) {
    return "SFZ budget is invalid";
  }
  if (!dspIdlePolicyIsValid(options.dspIdlePolicy)) {
    return "DSP idle policy is invalid";
  }
  if (options.ratePolicy.mode == SampleRateMode::fixed &&
      options.dspSampleRate != options.ratePolicy.fixedRate) {
    return "fixed DSP sample rate must match the configured rate";
  }
  if (options.channelCount == 0 || options.channelCount > 16) {
    return "PipeWire channel count must be between one and sixteen";
  }
  if (streamChannelCount(options, true) > pipeline.maxChannels()) {
    return "PipeWire input channel count must not exceed the DSP width";
  }
  const auto outputError = validateOutputConfiguration(options.outputConfiguration);
  if (!outputError.empty()) return outputError;
  if (options.outputConfiguration.mode == OutputMode::multiple &&
      (streamChannelCount(options, true) != 2 || options.channelCount != outputDspChannelCount(options.outputConfiguration))) {
    return "multiple mode requires stereo input and the configured DSP width";
  }
  if (options.maxFrames < 32 ||
      options.maxFrames > static_cast<std::uint32_t>(INT_MAX) / kSampleBytes) {
    return "PipeWire maximum frame count is outside its supported range";
  }
  if (options.ringCapacityFrames < options.maxFrames) {
    return "PipeWire ring capacity must be at least the maximum frame count";
  }
  if (pipeline.sampleRate() != static_cast<float>(options.dspSampleRate) ||
      (!options.inferChannelsFromPreset && pipeline.maxChannels() < options.channelCount) ||
      pipeline.maxFrames() < options.maxFrames) {
    return "DSP pipeline format does not cover the requested PipeWire format";
  }
  return {};
}

PipeWireRunResult runPipeWirePipeline(std::unique_ptr<DspPipeline> pipeline,
                                      const PipeWirePipelineOptions &options,
                                      PipeWireRunMode mode) {
  if (pipeline == nullptr) {
    return validationError("DSP pipeline must not be null");
  }
  const auto validation = validateOptions(*pipeline, options);
  if (!validation.empty()) {
    return validationError(validation);
  }
  try {
    auto library = PipeWireLibraryScope{};
    auto runtime = PipeWireRuntime(std::move(pipeline), options, mode);
    if (createMainLoop(runtime) && configureCompletionSources(runtime) &&
        createControlServer(runtime) && createAudioClient(runtime)) {
      const auto result = pw_main_loop_run(runtime.mainLoop);
      if (result < 0 && runtime.error.empty()) {
        failRuntime(runtime, systemError("PipeWire main loop failed", result));
      } else if (!runtime.completed && runtime.error.empty()) {
        failRuntime(runtime, "PipeWire main loop stopped before completion");
      }
    }
    return {.success = runtime.completed && runtime.error.empty(),
            .error = runtime.error,
            .overrunFrames = runtime.retiredOverrunFrames + runtime.audioBuffers->ring.overrunFrames(),
            .underrunFrames = runtime.retiredUnderrunFrames + runtime.audioBuffers->ring.underrunFrames(),
            .processingErrors =
                runtime.processingErrors.load(std::memory_order_relaxed)};
  } catch (const std::exception &error) {
    return validationError(std::string("cannot prepare PipeWire pipeline: ") +
                           error.what());
  }
}

} // namespace pipetune
