# PipeTune architecture

## Scope and integration choice

PipeTune is a normal per-user PipeWire client process. It is not a PipeWire
daemon plugin or a PulseAudio loadable module. Single mode publishes a linked
stream pair that WirePlumber inserts as a transparent playback filter. Multiple
mode exposes a stereo Processed sink and an N-channel Direct sink. Processed
runs one DSP pipeline; Direct bypasses it. PipeWire mixes both paths into the
private distribution sink, which maps numbered channels to explicitly selected
devices. Native PipeWire applications and applications served by
`pipewire-pulse` can use either public sink.

The daemon owns output configuration, observes device identities and controls,
and creates its streams. PipeWire's standard combine-stream module handles
per-device timing and resampling. PipeTune's WirePlumber policy manages the
visibility, default-selection restoration, and Processed-volume persistence needed
by multiple mode. Physical profiles and physical device controls are observed,
not rewritten by the daemon. Single mode retains OS output selection; multiple
mode exposes separate Processed and Direct volume and mute controls while
selecting physical devices in PipeTune.

The minimum PipeWire version is 1.0.5. WirePlumber 0.4 and 0.5 use the same
configuration model, with different session-policy integration where needed.

PipeTune flushes each owned distribution output when it becomes paused. The
[PipeWire 1.0.5 combine module](https://github.com/PipeWire/pipewire/blob/1.0.5/src/modules/module-combine-stream.c)
clears its delay lines on pause but retains queued output buffers; unequal
queues can shift one device and replay audio from a previous source activation.
`pipewire_distribution_stream.cpp` adds the cleanup through public stream
events and `pw_stream_flush`, as used by the
[official loopback module](https://github.com/PipeWire/pipewire/blob/1.0.5/src/modules/module-loopback.c).
The audio executable exports `pw_stream_new` so this policy also covers streams
created inside the loaded combine module. Creation delegates to libpipewire
with `RTLD_NEXT`; only streams carrying both PipeTune's managed-output marker
and an output identity receive the listener. Destruction removes the listener.
This uses the public ABI without modifying the system module or its private data.

Each package builds EffeTune, yyjson, and PFFFT from source for one target
architecture. The PipeTune executable explicitly loads one validated private
shared DSP backend. Scalar is the compatibility default. SIMD CPU support is
checked before `dlopen`, and every loaded library must match PipeTune's ABI and
complete DSP catalog. See [the DSP backend notes](dsp-backends.md) for the
backend variants, fallback rules, and benchmark procedure.

## Playback graph

The single-mode steady-state graph is:

```text
application 1 --+
application 2 --+--> PipeWire mix --> PipeTune filter input
application 3 --+                          |
                                           v
                                  EffeTune DSP or bypass
                                           |
                                           v
                                  PipeTune filter output
                                           |
                                           v
                             PipeWire master output volume
                                           |
                                           v
                               WirePlumber default device
```

Per-application volumes are applied to application streams before PipeWire
mixes them. The mixed PCM enters PipeTune once. In preset mode it passes
through the selected native EffeTune pipeline; in bypass mode it is copied
unchanged. The ordinary sink volume and mute are applied after the filter.

In single mode, PipeTune publishes this node contract:

| Property | Filter input | Filter output |
| --- | --- | --- |
| `media.class` | `Audio/Sink` | `Stream/Output/Audio` |
| `node.name` | `pipetune_sink` | `pipetune_sink.output` |
| `node.link-group` | shared stable value | shared stable value |
| `filter.smart` | `true` | omitted |
| `filter.smart.name` | `net.kekyo.pipetune` | omitted |
| `media.role` | `DSP` | `PipeTune-Filter-Output` |
| `node.pipetune.internal` | `true` | omitted |
| `target.endpoint` | `endpoint.pipetune.playback` | omitted |
| `node.pipetune.target-endpoint` | `endpoint.pipetune.playback` | omitted |
| `node.passive` | omitted | `true` |
| `stream.dont-remix` | omitted | `true` |

Both nodes also publish planar float format, channel count, a shared node
group, `state.restore-props=false`, and channel-mixer bounds fixed at unity.
The output has no `target.object`; WirePlumber policy chooses and reconnects
the downstream sink. Only the output stream requests autoconnection. The input
exists as the policy-visible sink side of the filter pair.

### WirePlumber 0.5

WirePlumber 0.5 recognizes the input node's smart-filter properties and the
shared link group. Its smart-filter policy diverts matching playback streams
to the filter input and connects the filter output to the ordinary default
sink. A change to the desktop default output therefore changes the downstream
link without a PipeTune control request.

`pipetune setup` also installs the visibility component at the standard 0.5
configuration and data locations:

```text
$XDG_CONFIG_HOME/wireplumber/wireplumber.conf.d/60-pipetune-node-visibility.conf
$XDG_DATA_HOME/wireplumber/scripts/pipetune-node-visibility.lua
```

When `XDG_DATA_HOME` is unset, its standard `$HOME/.local/share` fallback is
used.

### WirePlumber 0.4

WirePlumber 0.4 does not implement the 0.5 smart-filter policy. `pipetune
setup` installs two configuration fragments and three runtime policy scripts:

```text
$XDG_CONFIG_HOME/wireplumber/policy.lua.d/60-pipetune-filter.lua
$XDG_CONFIG_HOME/wireplumber/main.lua.d/60-pipetune-streams.lua
$XDG_CONFIG_HOME/wireplumber/scripts/pipetune-endpoint-client.lua
$XDG_CONFIG_HOME/wireplumber/scripts/pipetune-endpoint-device.lua
$XDG_CONFIG_HOME/wireplumber/scripts/pipetune-node-visibility.lua
```

The `60-` prefix makes the fragment run after WirePlumber's endpoint defaults
and before its `90-enable-all.lua`. The stream fragment disables generic
property restoration for the public multiple-output input using a Lua boolean;
the dedicated master-control policy handles restoration instead. The policy
fragment declares playback and capture roles,
paired endpoints, and replaces the stock 0.4 endpoint-client and
endpoint-device components with PipeTune's 0.4.17-derived compatibility
scripts. This also supplies the role and filter exclusions missing from early
0.4 releases.

Application playback streams are mixed at the playback endpoint and linked to
the filter input. Releases before 0.4.16 do not copy `target.endpoint` into the
session item, so the input also publishes
`node.pipetune.target-endpoint`; the compatibility device policy accepts
either property. The filter output uses a dedicated role and is excluded from
client endpoint routing, then the device policy links it to the current
default sink. The capture endpoint preserves ordinary source routing while
endpoint policy is active.

Both WirePlumber versions run the same visibility policy. It removes all
permissions for the marked filter input and the 0.4 endpoint backing nodes from
every client except WirePlumber, the PipeTune daemon, and the client that owns
the node. PipeTune retains access to the WirePlumber-owned endpoint backing
nodes. When a client owns an active audio playback or capture stream, the policy
temporarily restores that client's permissions so the stream can link through
the hidden endpoint. It removes the permissions again after the client's last
audio stream disappears. Desktop control panels and other clients without an
audio stream therefore do not receive the internal nodes.

Setup snapshots and atomically updates all seven managed files, then restarts
`pipewire.service`, `wireplumber.service`, and `pipewire-pulse.service` in one
user-systemd transaction if any changed. WirePlumber 0.5 ignores the 0.4 Lua
configuration path and uses the smart-filter properties instead. `pipetune
unsetup` removes all seven files and restarts the same audio stack when
necessary.

### Multiple-output routing and channel identity

```text
applications --> Processed stereo sink --> DSP or bypass --> Processed gain --+
                                                                           |
applications --> Direct N-channel sink --> Direct soft volume --------------+--> private distribution
                                                                                       |
                                                                           +-----------+-----------+
                                                                           |                       |
                                                                    selected device A       selected device B
```

The Processed sink is marked `node.pipetune.public-input`,
`node.pipetune.public-sink`, and `node.pipetune.aggregate`; it does not request
smart-filter insertion into a second playback path. Its output targets
`<input-name>.distribution` and is marked `node.pipetune.managed-output`.
The Direct sink is marked `node.pipetune.public-sink` and
`node.pipetune.direct`; a PipeWire loopback maps standard multichannel positions
by index to the private AUX bus, with the same `N` as the saved output slot
count (at least two). Distribution uses numbered AUX channels with explicit
`combine.audio.position` mappings into each physical device's
ordered channel positions. `stream.dont-remix`, `node.dont-fallback`, and
`node.dont-move` prevent implicit channel mixing and routing to another device.
The module runs in the client context and is owned by the daemon. See the
[combine-stream contract](https://docs.pipewire.org/page_module_combine_stream.html).

`OutputConfiguration` stores mode, identified devices with an enabled flag,
and up to sixteen final DSP channel slots. The slot index is the EffeTune
channel number minus one. A slot associates a saved output ID and physical
channel index with an optional purpose label. Disabled, disconnected, and
reserved slots keep their numbers. Only explicit channel moves or reviewed
device reassignment change an existing assignment. New devices append all
channels from their current output profile. Profiles are read-only; a changed
profile or channel layout requires reassignment.

The Processed input remains stereo. Multiple-mode DSP width is the
larger of two and the saved slot count. Additional channels start silent;
Matrix or other preset processing must generate their output. Bypass preserves
this routing and leaves additional Processed channels silent. Direct supplies
its numbered channels without DSP. Both sources can play at once and are
summed without automatic gain control. Temporary device loss does not shrink
the DSP width or repurpose its channels.

Device resolution uses persistent API, location, device-port, vendor, product,
and available serial information, followed by the saved profile and ordered
channel layout. Runtime node IDs and object serials are not saved. A matching
identity with a changed layout is distinct from an absent or ambiguous device.
Only a unique complete match can receive its assigned audio. Observed object
serials associate live controls and timing with the current connection.

While the public multiple-output sinks exist, the shared policy hides physical
outputs from ordinary selectors and playback clients, preserving the access
needed by node owners, the daemon, and WirePlumber. It saves the configured
default sink's value, type, and absence before selecting Processed initially.
An explicit OS selection of Direct remains the preferred managed default
across mode changes and daemon restarts. External selections become the
eventual restoration preference. Returning to single mode or removing the
daemon restores permissions and the prior physical default while the managed
selection is absent, including after an abnormal exit. Recovery records are
scoped to the server and connection generations; they cannot restore permissions to reused
object IDs. The policy uses the public
[Metadata and Client APIs](https://pipewire.pages.freedesktop.org/wireplumber/scripting/lua_api/lua_proxies_api.html)
and persists restoration state before changing the defaults.

Output changes form one control transaction: validate assignments, prepare the
DSP at the new width, replace the graph outside audio callbacks, and confirm
negotiation before committing the configuration revision. An optional preset
in the same request is prepared at the new width; null selects bypass. Invalid
DSP settings, connection failures, and the five-second negotiation deadline
restore the previous configuration and processing state. A stale expected
revision rejects the request. Rate transitions and output changes are
serialized. Device inventory notifications can rebuild resolved targets without
changing saved assignments; volume and timing notifications do not rebuild the
distribution graph.

### Multiple-output master controls

The multiple-output path exposes a stereo Processed sink and an N-channel
Direct sink. Processed gain and mute apply after DSP, before distribution.
The Processed sink's software gain remains unity. Direct uses standard
PipeWire soft volume and mute independently before the two paths mix. The
distribution sink stays at unity and does not expose a common master control.
The daemon keeps the Processed controls outside the lifetime of its PipeWire
nodes, so rate changes and policy recovery retain
the current values.

The shared WirePlumber policy persists normalized Processed gain and mute per
public node name in the `pipetune-master-output` State file. Direct uses
standard PipeWire property restoration. Processed changes are coalesced for
one second in the policy process; no audio callback performs file I/O. A new
daemon publishes `node.pipetune.master-state=restore` and keeps its output
silent until it receives the initial controls. After accepting them it
publishes `retained`, including on replacement nodes. Policy restarts observe
and save those live controls instead of applying older disk state. This also
avoids sharing the generic `DSP` role's standard volume restore key.

`state.restore-props=false` remains in effect on Processed for the standard restore policy.
Simply enabling it restores saved controls again when WirePlumber rediscovers
a surviving daemon, which can overwrite newer values that have not yet been
written. The dedicated policy uses the public
[State API](https://pipewire.pages.freedesktop.org/wireplumber/scripting/lua_api/lua_state_api.html)
and [node parameter notifications](https://pipewire.pages.freedesktop.org/wireplumber/library/c_api/pipewire_object_api.html).

### Observed output controls and timing

`outputVolumes` reports physical mute, scalar gain, and effective channel gains
by current node serial. These values are separate from the public master
controls. Missing values stay unknown, and soft gain is not multiplied into an
already effective channel gain. The UI displays a range for unequal gains
without assuming that report order matches the saved channel mapping.

`outputTimings` reports each resolved enabled output's path activity, downstream
latency, and estimated compensation. Activity requires the current distribution
stream, target generation, channel slots, and all required links to match.
Complete running paths are active; complete paused paths are idle; incomplete
paths are pending; node/link errors or wrong targets are errors. Device presence
alone does not establish activity.

The observer combines public input-direction port latency ranges with actual
per-node graph rate and quantum from Profiler reports. Only when every resolved
enabled output has an active path and valid timing does it estimate the delay
as the greatest reported latency minus that output's latency. Disconnected or
disabled outputs are excluded. Missing clocks, invalid values, obsolete
generations or slot mappings, and transitions leave estimates unknown.
Single mode publishes no multiple-output timings.

The estimate does not read combine-stream's private compensation buffer and
does not measure acoustic arrival. Deliberate EffeTune Time Alignment remains
in the DSP and is not a second physical compensation setting. Public APIs are
documented by [SPA latency](https://docs.pipewire.org/group__spa__param.html)
and the [Profiler interface](https://docs.pipewire.org/group__pw__profiler.html).
Profiler protocol registration lives with its PipeWire context; observation
subscriptions can stop and restart without unloading that registration.

## Real-time data flow

The two PipeWire streams use F32P PCM with one plane per channel:

1. The input callback dequeues a capture buffer and validates its planes,
   strides, chunk bounds, and frame count.
2. It copies one bounded block into preallocated planar scratch storage.
3. A preallocated streaming converter changes negotiated PipeWire PCM to the
   configured DSP rate when those rates differ.
4. Preset mode processes that block in place with EffeTune unless silent-input
   suspension is already active; bypass mode skips the engine.
5. A second streaming converter returns fixed-rate DSP output to the
   negotiated PipeWire PCM rate.
6. The block is written to a preallocated single-producer/single-consumer
   planar ring.
7. The output callback reads available frames into its PipeWire buffer and
   smooths transitions into and out of underrun silence.

If the ring is full, the newest input tail that does not fit is discarded.
Overrun, underrun, and processing-error counts are exposed in runtime status.
Fully consumed input chunks are returned with zero valid size so a
property-only graph wake cannot republish retained PCM.

When an active PipeWire stream returns from `STREAMING` to `PAUSED`, PipeTune
flushes that stream's PipeWire queue and discards its internal output queue.
The next activation therefore starts behind the silence guard instead of
replaying PCM retained from the previous application stream.

No mutex, allocation, filesystem access, JSON parsing, socket operation, or
DSP destruction occurs in a PipeWire process callback. Preset construction
happens on the control thread. A hazard-protected pipeline slot swaps a
prepared pipeline atomically and defers reclamation until no real-time callback
can still reference it.

## Silent-input DSP suspension

The optional idle policy is `ignore` or 100 through 5000 ms in 100 ms steps.
Detection runs after input sample-rate conversion, at the DSP rate. A block is
silent only when every channel sample is positive or negative floating-point
zero; any other bit pattern, including a subnormal value, wakes the pipeline.
A mixed block is treated as active so its first nonzero sample is never lost.

After the first fully silent block, the active preset continues processing for
the configured number of DSP frames. This tail-draining interval intentionally
retains delay, reverb, and source-generator output. At the deadline, the
current output receives a 5 ms fade to exact zero and the EffeTune engine is
reset. Later silent blocks are zero-filled without entering the native DSP,
and the cumulative DSP frame/time counters stop advancing. The first later
nonzero block is processed immediately.

Pipeline replacement, rate changes, backend changes, and idle-policy changes
wake and reset the detector. Bypass has its own activity state and preserves
PCM without using the idle controller. Policy, activity, and generation are
published from one lock-free atomic word so a stale real-time callback cannot
overwrite a newer control-thread policy or bypass transition.

## Sample-rate negotiation and transitions

PipeTune supports two rate modes:

- Automatic advertises an F32P rate range from 8 kHz through 768 kHz on both
  filter nodes. PipeTune rebuilds the EffeTune pipeline at the negotiated PCM
  rate.
- Fixed requests one of 44.1, 48, 96, 192, or 384 kHz for both filter nodes.
  EffeTune remains at that selected rate. If PipeWire negotiates another PCM
  rate, PipeTune converts immediately before and after the DSP boundary. In
  multiple mode, the Direct loopback requests the same selected rate.

Both filter nodes must negotiate the same PCM rate. A disagreement is an error.
The graph's actual time-domain rate is reported independently from
`pw_time.rate`. Under a fixed Suggest policy, PipeWire may select another PCM
or graph rate without changing the DSP rate. A Force request that the graph
does not apply is exposed as a rate diagnostic, while the internal rate bridge
keeps the selected DSP rate usable.

For a fixed rate, Suggest publishes `node.rate` as a preference. Force also
publishes `node.force-rate=0` on the output stream while it is active. Neither
mode edits PipeWire's global clock configuration. Enforcement has no effect in
Automatic mode because no fixed denominator is requested.

A live rate change runs outside the real-time callbacks:

1. serialize the request and mark the filter as transitioning;
2. disconnect both streams and discard queued PCM;
3. recreate their properties and format parameters for the new policy;
4. reconnect and wait for both formats to resolve;
5. rebuild the active preset or bypass pipeline at the negotiated rate; and
6. publish the final status or the transition diagnostic.

A short silent interval is intentional. The output uses a 5 ms fade-out,
suppresses at least the first 20 ms of queued PCM after a discontinuity, and
uses a 5 ms fade-in. Frames emitted while the input remains empty do not
consume that guard, so a delayed tail from a stopped stream cannot resume after
the initial silence. The same boundary smoothing covers PipeWire format loss
and ordinary ring underruns. Preset, bypass, and backend mutations are
serialized with the transition so no partially rebuilt state becomes visible.

## Preset to native DSP mapping

At build time, `tools/generate-dsp-catalog.mjs` combines:

- EffeTune's `dsp/registry.inc`;
- display names and native type names in `plugins/plugins.txt`; and
- each native plugin's `params.json`.

The generated catalog packs JSON parameters into the exact native ABI expected
by EffeTune. Tests compare those packed parameters with EffeTune's JavaScript
packer and compare native PCM output with EffeTune's parity corpus.

The pinned EffeTune 2.23.0 registry contains 122 native kernels. PipeTune supports
its 16-channel Multi Channel Panel layout, individual channels through 16,
paired routes through 15/16, and hexadecimal Matrix routes.
An omitted or null [channel selection](https://github.com/Frieve-A/effetune/blob/v2.23.0/js/audio/dsp-pipeline-descriptor.js)
selects channel 1 for a mono pipeline and the first stereo pair for wider pipelines.

Just Intonation follows the [DSP rate and channel restrictions](https://github.com/Frieve-A/effetune/blob/v2.23.0/plugins/modulation/just_intonation.js#L10-L15).
Mode Swap, Swing, Room Tuning Reverb and Speaker Virtualizer also check the current format.
Only eligible stages contribute to the inferred channel layout and compensated latency.
MD Simulator reports [mode-dependent latency](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/lofi/md_simulator/kernel.cpp#L170-L178).
A live mode change and its compensation take effect at the same block boundary.

The remote editor sees only the pipeline after omitting [externally hosted plug-ins](https://github.com/Frieve-A/effetune/blob/v2.23.0/js/native/plugin-host-formats.js).
Remote indices address this visible sequence. The local recipe retains the original VST 3 and Audio Unit
stages and their saved state across edits. PipeTune never loads these plug-ins.
The [remote save command](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/remote-v1.md) persists only the visible pipeline.
The daemon serializes writes to `pipetune/remote-presets.json` under the user configuration directory.
A saved name takes precedence in remote lookups. The EffeTune catalog stays unchanged.

Remote edits and preset reloads reuse the running [Channel Divider](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/basics/channel_divider/kernel.cpp)
when only `f1`, `f2`, or `f3` change. The kernel crossfades between filters while upstream delays
and reverbs keep their history. Band count and slope changes go through the usual preparation
path so a new band count can change the output width.

PipeTune can load MD Simulator and all nine effects added in 2.5.0. It regenerates and stages the
convolution assets for FIR Crossover, 5Band FIR PEQ, Group Delay EQ, and Group
Delay PEQ from their serialized design parameters. Headphone EQ uses the measurement
and target curves embedded in the preset. The updated Tube Simulator
includes output-transformer magnetics, and Phase Select EQ accepts left/right
balance selection alongside frequency and phase.

Live Audio Send and Receive mark host-managed network transport. PipeTune reports enabled markers as
Ignored with a warning and displays disabled markers as Off. The local graph derives its channel count,
bus routing, and latency from the effects that actually process PipeWire audio.
[Upstream control plugins](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/control.md)

Tonal Balance EQ and Rhythm Analyzer use the normal preset pipeline with no
external assets and zero reported latency. Rhythm remains active with its
click disabled. Rate/backend rebuilds and preset reloads create fresh
measurement state. Silence suspension resets both effects like other DSPs;
Ignore continues processing without a host reset. Their [upstream contracts](https://github.com/Frieve-A/effetune/tree/v2.13.0/docs/dsp/effects)
define measurement and selected-channel behavior.

Adaptive Prediction executes on one channel or a selected pair, with independent
learning state per channel and zero reported latency. Active processing wider
than two channels is rejected. Its learning state is not serialized: reload,
rate/backend rebuild, and silence suspension reset it. Cassette Artifacts packs
all five upstream processing modes through the generated parameter catalog.

Attack Tonal Balance and Bass Extender use the normal preset pipeline. Bass
Extender rejects processing widths above two channels; its supported rates
are defined by the [upstream kernel](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/saturation/bass_extender/kernel.cpp).
Bass Management requires explicit All selection and validates the packed
roles, routes, subwoofer masks, and crossover slopes against the prepared
stream width. IIR needs no asset. Linear generates diagonal low-pass FIR
paths using the [upstream design](https://github.com/Frieve-A/effetune/blob/v2.13.0/js/bass-management/design-core.js)
and the existing pointer-safe asset-copy ABI. Design and allocation occur
outside the audio callback. The 32 MiB check includes the asset, convolver,
and processing buffers; preparation and activation are distinct states.
Rate and backend rebuilds regenerate the filters from the retained recipe.

Nine visualization-only analyzers, including Chroma Spiral and Analog Meter, are omitted
before parameter packing and the 96-node limit. They contribute no bus
transfers, warnings, or latency. FM Radio Simulator, TV Audio Simulator, and
MultiChannel Panel retain their audio processing with telemetry disabled.

Crosstalk Cancellation resolves the four measurement IDs against
`measurement-backups` in the shared EffeTune configuration directory. It
validates and decodes the exported float32 responses, then designs true-stereo
filters in double precision following the
[v2.8.0 design contract](https://github.com/Frieve-A/effetune/blob/v2.8.0/js/crosstalk-cancellation/design-core.js).
The retained recipe keeps its measurement directory across rate/backend rebuilds.
The active preset monitor also watches referenced JSON files, including missing
files and their existing ancestors, so backup creation and replacement trigger
preparation away from the audio thread. Invalid measurements omit that node and
are reported through the existing warning/status paths.

SoundFont Note Player, IR Reverb, Room EQ, and Distortion Correction also read data from the
EffeTune desktop directory. The host owns asynchronous reads, the native FFmpeg
decoder, dependency watching, cache validation, and process-wide memory
reservations. `asset-preparation/` owns the source-independent SFZ semantics,
IR preparation, measurement analysis, and Room EQ filter design. These C++20
libraries have no PipeWire, GTK, filesystem, or decoder dependency; their
in-memory drivers build independently. See [asset preparation](asset-preparation.md)
for the upstream port map and replacement boundary.

Distortion Correction uses the fitted coefficients in the measurement backup. It maps
selected channels to their physical speaker indices so a preset can apply correction to
a single speaker or pair. [Upstream playback contract](https://github.com/Frieve-A/effetune/blob/v2.23.0/plugins/others/speaker_distortion_correction.js)

Room EQ and Crosstalk Cancellation use measurements whose root object omits `effectPipeline`.
Room EQ rejects an ineligible selection before replacing the active graph. Crosstalk Cancellation
keeps the measurement dependencies watched and omits the affected node with a warning.
[Upstream measurement eligibility](https://github.com/Frieve-A/effetune/blob/v2.18.0/js/measurement-store/client.js)

Note Player uses the stable native type `SFZNotePlayerPlugin` for asset and
processing decisions, with the new `SoundFont Note Player` display name in
presets. SF2/SF3 selections reject the candidate with a format diagnostic.
The distinct MIDI-only `SoundFontPlayerPlugin` is omitted with a warning;
it is not a visualization-only analyzer. Neither MIDI input nor SF2/SF3
preparation is part of this integration.

Preparation runs on the existing control dispatcher through cardio/GIO, outside
the audio callback. A cancellable asynchronous mutex serializes preparation;
completed immutable payloads can be shared while pipelines are constructed.
The old pipeline remains active until the candidate is ready and its source
snapshots still match. Cache entries never substitute for missing originals.
The process reserves preparation and retained/native asset footprints together,
including old and new pipelines, before allocating bounded working buffers.
The disk cache is separately limited to 2 GiB by default and is reconstructible.

At load time, `src/dsp_pipeline.cpp`:

1. bounds the input to 8 MiB and parses it with vendored yyjson;
2. accepts the canonical `pipeline` array and EffeTune's legacy forms;
3. applies enabled section, bus, and channel routing;
4. omits disabled nodes;
5. asynchronously prepares registered assets or regenerates parameter-derived
   FIRs, retaining source dependencies and diagnostics;
6. creates up to 96 native DSP instances;
7. copies prepared assets through PipeTune's pointer-safe backend extension
   and finishes SFZ/IR/Room activation before publication;
8. configures one EffeTune engine for the complete routed pipeline; and
9. reads the configured pipeline latency from EffeTune's native ABI.

EffeTune computes latency per channel while configuring the pipeline. It
aligns the selected input channels before a DSP can mix them, as well as
shorter additive-merge and output paths. A send aligns its working copy and
preserves the source bus. The aggregate is reported through
`et_pipeline_latency`; PipeTune uses that value directly. See the
[upstream pipeline contract](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/README.md).
Intentional Time Alignment delays remain outside this compensation.

Reset preserves the preset's parameters and prepared assets without
allocation. PipeTune retains structured parameter bytes and reapplies them
after engine reset because the [upstream Matrix reset](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/basics/matrix/kernel.cpp)
restores its default routes. This also preserves custom Matrix routing after
silent-input suspension.

PipeTune continues to consume EffeTune app pipeline documents rather than the
experimental Graph v1 document format. EffeTune's desktop Pipeline Analyzer
and OpenHome playback control are also outside PipeTune's filter and control
surfaces.

Invalid JSON, invalid routing, invalid known-DSP parameters, or native engine
errors reject the complete load. A failed live load leaves the previous
pipeline active.

## Local control

The default endpoint is `$XDG_RUNTIME_DIR/pipetune/control.sock`. Its directory
and socket are user-only, peers are checked with `SO_PEERCRED`, messages are
bounded newline-framed JSON, and only the owning effective user is accepted.
There is no network listener.

Supported commands are:

- status;
- load and atomically activate another `.effetune_preset`;
- bypass DSP and activate transparent pass-through;
- set an Automatic or fixed sample-rate policy;
- set the scalar or SIMD native DSP backend;
- set or ignore the silent-input DSP timeout;
- replace output configuration, optionally with a preset or bypass; and
- subscribe to an initial status event and later publications.

Status contains processing mode, independent DSP activity, active preset,
input telemetry, the idle policy, DSP and graph rates, transition state, DSP
performance counters, configured and effective backend variants,
availability, fallback, and diagnostics. It also contains configured output
assignments, the live output inventory and its readiness, physical controls,
path activity, and timing estimates. Observations are not persisted as settings.

The subscriber server uses an `eventfd` wakeup and bounded, coalescing output
per client. Preset activation and relevant PipeWire state transitions request a
fresh publication outside the real-time callbacks. Slow subscribers cannot
accumulate an unbounded history.

The control service poll loop also observes an inotify descriptor for the
active preset. It watches both the file and its parent so in-place close-write,
atomic replacement, deletion, and recreation are detected. Reloading happens
on the control thread under the same pipeline-mutation boundary as an explicit
load. The candidate pipeline is parsed and fully constructed before the active
slot is replaced. Failure therefore preserves the previous pipeline, active
path, plugin count, and configuration revision while publishing a
configuration diagnostic. A later filesystem event retries the load. A
sample-rate transition defers the attempt until the transition completes, and
bypass removes the active watch.

## Managed startup and preferences

The systemd user unit starts `pipetune daemon` with the optional configuration
path `$XDG_CONFIG_HOME/pipetune/environment`. Supported assignments are:

- `PIPETUNE_PRESET` with an absolute preset path;
- `PIPETUNE_RATE` with `automatic` or a supported fixed rate;
- `PIPETUNE_RATE_ENFORCEMENT` with `suggest` or `force`;
- `PIPETUNE_DSP_BACKEND` with `scalar` or `simd`;
- `PIPETUNE_DSP_SIMD_VARIANT` with `auto` or an applicable fixed tier;
- `PIPETUNE_DSP_IDLE_TIMEOUT` with `ignore` or 100 through 5000 ms in
  100 ms steps; and
- `PIPETUNE_OUTPUT` with the quoted JSON mode, identified outputs, and slots.

An absent preset selects bypass. Missing rate assignments select
Automatic-and-suggest. Missing backend assignments select scalar with
automatic SIMD dispatch preference. A missing idle assignment selects
`ignore`; a missing output assignment selects single mode. Preset, rate,
backend, idle, and output updates use one atomic writer and
preserve the other selections. Obsolete or unknown
assignments are rejected; `pipetune config reset` replaces such a file without
first parsing it.

Malformed configuration, an unavailable preset, or a preset that fails
validation degrades to bypass instead of terminating the audio service. The
diagnostic is retained in runtime status. Configured SIMD falls back through
usable lower variants or to scalar according to the backend rules.

The installed service is ordered after PipeWire and WirePlumber and uses
`Restart=on-failure`. Start limiting allows at most three starts in 30 seconds,
so a permanent startup error cannot repeatedly remove and recreate the audio
graph. Default restoration belongs to the session policy rather than a service
stop command, so abnormal daemon exits also release multiple-output routing.
Removing or stopping PipeTune removes its nodes and restores normal selection.

The setup and unsetup coordinators invoke `systemctl` and `pipetune-gtk` with
direct argument vectors and no shell. Setup serializes per-user management
with an advisory lock and checks a versioned record below `XDG_STATE_HOME`,
the exact contents of all seven managed WirePlumber files, service enablement
and activity, and the GTK autostart mask. Plain setup returns once these are
current; `--force` repeats the workflow. Setup snapshots the managed
configuration, WirePlumber 0.4/0.5 policy files, and service state before
mutation. A later failure triggers best-effort rollback. Unsetup removes the
completion record and only PipeTune-managed files, preserving a custom GTK
autostart override through its reserved backup.

## GTK control plane

`pipetune-gtk` is a single-instance `GtkApplication`. Its GIO client keeps one
asynchronous subscription connection and uses separate asynchronous requests
for preset, bypass, rate-policy, DSP-backend, DSP-idle, and output changes.
The Output page provides device selection, a final-channel mapping table,
purpose editing, and before/after reviews for channel moves and reassignment.
It displays separate Processed DSP peaks and post-mix distribution peaks.
Volume and timing observations update individual labels without replacing an
editor or sending configuration requests.

During primary application startup, a separate GIO subprocess client invokes
the installed CLI as `pipetune setup --no-launch-gtk`. Control subscription
initialization waits for this asynchronous check. The UI remains responsive
and read-only while it is pending. A setup failure is retained in the action
log and sent through `GNotification` for a hidden launch, after which GTK
still starts its control subscription. Secondary application activations do
not run setup again.

EffeTune desktop presets are stored together in one JSON object, so a saved
choice is materialized as a deterministic private standalone snapshot before
the daemon loads it. When a valid catalog refresh changes the entry whose
snapshot path matches the daemon's active preset, GTK compares serialized
contents and atomically replaces only that snapshot. This gives the daemon's
ordinary active-file monitor one consistent source of reload events. Invalid
catalog refreshes, unchanged contents, and non-active entries do not touch the
active snapshot. The same reconciliation runs when daemon status first reports
a different active path, covering updates made while GTK was stopped.

Runtime counters and cumulative native EffeTune processing time are published
once per second. The GUI derives a per-frame interval average and divides it by
the frame duration implied by the negotiated input rate to show DSP Load. The
graph is capped at 100%, while overload text retains the actual value. A retry
timer reconnects a lost subscription; status itself is not polled. Sleeping
DSP activity replaces the Load percentage with `Suspended`.

The settings transaction applies live changes in rate, backend, idle policy,
then output configuration and processing order. A simultaneous output/preset
change is one request and must confirm both results. A multiple-mode draft
without a selected device waits locally for selection. Apply persists the
complete confirmed snapshot. Cancel restores the captured live baseline before
hiding the window. The Advanced
default is bypass, Automatic-and-suggest, scalar, automatic SIMD preference,
ignored silent-input suspension, and single output mode.

The tray backend discovers a StatusNotifierItem host first. If none is
available on X11, it uses the `GtkStatusIcon` and XEmbed compatibility path. A
hidden start remains unmapped even when neither tray transport has a host; a
later explicit activation presents the existing singleton window.

## Known limits

- Processed desktop input is stereo; multiple mode supports up to sixteen final
  DSP slots and presents the same slot width on Direct. Direct runs also accept
  one through sixteen channels. PipeTune does
  not import EffeTune's separate custom audio-device configuration.
- WirePlumber 0.4.17 can leave existing application streams suspended after a
  policy restart, including `stream.dont-remix=true` streams. Reopening the
  application's output restores playback. This also reproduces without
  PipeTune; the tested 0.5.8 product path resumes automatically. See the upstream
  [0.4 adapter](https://github.com/PipeWire/wireplumber/blob/0.4.17/modules/module-si-audio-adapter.c)
  and [0.5 adapter](https://github.com/PipeWire/wireplumber/blob/0.5.8/modules/module-si-audio-adapter.c).
- FIR Crossover requires an even output bus from 4 through 16 channels.
  PipeTune omits it with a warning when the active layout is incompatible.
- SFZ, IR Reverb, Room EQ, and Distortion Correction require the desktop registration, originals, or measurement
  backups described in the [user documentation](../../docs/en/details.md#external-assets).
  Browser-only records are not accessible through these desktop storage
  contracts.
- PipeTune does not provide a machine-wide service shared by multiple logged-in
  users.
