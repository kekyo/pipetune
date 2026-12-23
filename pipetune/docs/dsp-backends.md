# PipeTune native DSP backends

## Purpose and default

PipeTune packages the EffeTune DSP engine as a private shared-library family:

- `libeffetune-dsp-scalar.so` is the compatibility backend. PFFFT is built
  with `PFFFT_SIMD_DISABLE=1`, and the remaining DSP code uses the normal
  CMake Release compiler policy, with the i386 precision requirement below.
- `libeffetune-dsp-simd.so` enables PFFFT's architecture implementation where
  PFFFT provides one and explicitly enables GCC tree vectorization for the
  complete EffeTune DSP translation set at the package architecture's
  baseline.
- `libeffetune-dsp-simd-x86-64-v3.so`,
  `libeffetune-dsp-simd-x86-64-v4.so`, and
  `libeffetune-dsp-simd-arm64-sve.so` are installed only on applicable
  architectures. They compile the same DSP source set for a higher,
  runtime-checked ISA level.

`scalar` is the startup, missing-configuration, and configuration-reset
default. The SIMD backend is opt-in because a compiler is not required to
produce numerically identical instruction sequences after vectorization.
Neither backend uses `-Ofast`, `-ffast-math`, `-march=native`, or link-time
optimization.

This separation preserves one known compatibility path while allowing
PipeTune to select the highest usable optimized implementation or a
user-pinned tier. One pipeline always uses exactly one implementation.

Each private backend compiles the production C++ sources from EffeTune 2.23.0's
[`effetune_dsp_core` target](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/CMakeLists.txt),
including the graph core, `spectrum_tap.cpp`, and the engine's generated graph-capacity contract.
It inherits the target's include directories, per-source compile options and object dependencies.
PipeTune selects the CPU variant and hosts the routed pipeline through the C API, including
`et_pipeline_latency`. Graph v1 is not exposed as a preset format or control API.

EffeTune's [native audio host](https://github.com/Frieve-A/effetune/blob/v2.23.0/native/audio-engine/host/session.cpp)
creates and owns its own C++ engine. PipeTune keeps one engine in the selected backend
and handles PipeWire routing, power management and bypass itself.

Prepared convolution and SFZ assets cross a PipeTune-owned copy ABI implemented
with the public `et_instance_asset_begin_ptr`, commit, and abort functions.
The staging pointer stays inside the shared backend. No source below `deps/`
is edited, and no generated patch or private Engine access is needed.
The legacy WASM32 `et_instance_asset_begin` is not exported by PipeTune's loader.
SFZ admission queries `et_sample_player_preparation_bytes` on the selected
native backend using the actual rate, channel count, maximum block length,
and a minimum physical BPM of zero. See the [native host contract](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/README.md#native-midi-sample-player-hosts)
and [public declarations](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/include/effetune/abi.h).

Debug shared backends and their PFFFT libraries use `-Og` to reduce processing
overhead while preserving debugging support. Debug symbols, `ET_DEBUG_BUILD` allocation
checks, `-Werror`, and the existing floating-point policy remain enabled.
See [GCC's debug optimization policy](https://gcc.gnu.org/onlinedocs/gcc/Optimize-Options.html).

## Embedded analysis models

Every private backend links the upstream `effetune_tree_models` target. It embeds
three Rhythm Analyzer models, `rhythm_d_low`, `rhythm_d_mid`, and `rhythm_d_high`.
Their input data totals 124,120 bytes; this is not the size of the complete shared
library. Note Spectrogram's expanded HarmNet weights and new Timbre weights
are compiled from upstream
[HarmNet](https://github.com/Frieve-A/effetune/blob/v2.14.0/dsp/plugins/analyzer/note_spectrogram/harmnet_weights.h)
and [Timbre](https://github.com/Frieve-A/effetune/blob/v2.17.0/dsp/plugins/analyzer/note_spectrogram/timbre_weights.h)
headers. The analyzer still has no preset processing node in PipeTune. When a
pipeline uses SoundFont Note Player, the upstream engine allocates its analysis state
during initialization.
EffeTune 2.17.0 also compiles the
[drum model](https://github.com/Frieve-A/effetune/blob/v2.17.0/dsp/plugins/analyzer/rhythm_analyzer/drum_weights.h)
and [chord/key model](https://github.com/Frieve-A/effetune/blob/v2.17.0/dsp/plugins/analyzer/note_spectrogram/chord_key_weights.h)
into the backends. Rhythm performs drum analysis even with `dm=band` and clicks
disabled. SFZ uses the shared note analyzer with chord/key detection disabled.
The
[upstream model build](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/analyzer/tree_models/models.cmake)
requires Python 3.10 or later to validate the data and generate the embedding.
Python and separate model files are not runtime dependencies.

For 32-bit Arm, the
[upstream generator](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/analyzer/tree_models/embed_models.py)
emits ELF directives with `@progbits` and `@object`, while GNU Arm assembly uses
`@` for comments. PipeTune compiles a build-tree copy with those directive
suffixes changed to `%progbits` and `%object`. The conversion uses npm/npx,
`funcity-cli@1.5.0`, `funcity@1.5.0`, and `commander@12.1.0`; the last pin
keeps the CLI usable with Ubuntu 24.04's Node 18. The upstream sources, binary
models, validation, and original generated files are preserved. A generated-file
dependency chain serializes these conversions so first-use npx installs cannot
race in their shared cache; model generation and compilation remain parallel.

Level Meter, Note Spectrogram, Pitch Meter, Oscilloscope, Spectrogram, Spectrum Analyzer,
Stereo Meter, Chroma Spiral, and Analog Meter remain in the validated backend catalog but are excluded
from preset execution. They consume no active-node slots, add no latency,
and perform no bus transfers. Their exclusion is silent and does not apply
to effects that also modify audio. The catalog count is not a count of
user-executable effects; external-asset effects additionally require registered
source data as described in the user documentation.

## Architecture policy

The package contents and dispatch tiers are:

| Package architecture | Variant | Compiler/PFFFT policy | Runtime requirement |
| --- | --- | --- | --- |
| amd64 | `baseline` | x86 PFFFT; x86-64 compiler baseline | x86-64 SSE2 architectural baseline |
| amd64 | `x86-64-v3` | `-march=x86-64-v3` | GCC CPUID x86-64-v3 feature level |
| amd64 | `x86-64-v4` | `-march=x86-64-v4` | GCC CPUID x86-64-v4 feature level |
| i386 | `baseline` | x86 PFFFT; `-msse2 -mfpmath=sse` | CPUID SSE2 |
| i386 | `x86-64-v3` | x86-64-v3 feature-targeted 32-bit code | GCC CPUID x86-64-v3 feature level |
| arm64 | `baseline` | NEON PFFFT | AArch64 Advanced SIMD architectural baseline |
| arm64 | `sve` | NEON PFFFT; `-march=armv8-a+sve -msve-vector-bits=scalable` for auto-vectorized code | Linux `HWCAP_SVE` |
| armhf | `baseline` | NEON PFFFT; `-mfpu=neon` | Linux `HWCAP_NEON` |
| riscv64 | `baseline` | portable PFFFT; `-march=rv64gcv -mabi=lp64d` for auto-vectorized code | Linux RISC-V V HWCAP |

On i386, SoundFont Note Player, SoundFont Player, and Note Spectrogram use `-msse2 -mfpmath=sse`
in every backend. Their shared spectral analysis needs IEEE-width
intermediate arithmetic to match the official SFZ audio references; x87
excess precision changes note detection. Scalar PFFFT and the other Scalar
kernels retain their existing compiler policy. Debian trixie, the current
i386 package target, already requires SSE2. See the
[Debian i386 requirements](https://www.debian.org/releases/trixie/release-notes/issues.html#i386-reduced-support)
and [GCC floating-point precision options](https://gcc.gnu.org/onlinedocs/gcc/Optimize-Options.html).

Private i386 DSP translation units and upstream native tests also use
`-malign-double`. The 2.17.0 [sample-cache layout](https://github.com/Frieve-A/effetune/blob/v2.17.0/dsp/plugins/others/sfz/sample_cache.h)
requires eight-byte alignment for its 64-bit members. The setting is consistent
across the private C++ objects; callers keep the ordinary C ABI.

The Tube Simulator's file-local f64x2 helper triggers GCC's
[psABI diagnostic](https://gcc.gnu.org/onlinedocs/gcc/Warning-Options.html)
when compiled for the i386 scalar baseline. PipeTune suppresses that diagnostic
only for the Tube kernel source; the backend's other sources keep `-Werror`.
The upstream native Tube test includes the kernel in its own source file and
executes f64x2 arithmetic, so that test source uses `-msse2 -mfpmath=sse` on
i386. Its scalar/vector audio parity is checked by running the native test.

In the tested Debian trixie armhf image, the installed libstdc++ exports
`__aeabi_atexit@CXXABI_ARM_1.3.3`, but its installed symbols file omits that
entry. During dependency calculation, PipeTune copies the installed metadata
to a temporary [dpkg symbols override](https://manpages.debian.org/trixie/dpkg-dev/dpkg-shlibdeps.1.en.html)
and adds that one entry using the version from the existing
[Debian CXXABI_ARM node](https://sources.debian.org/src/gcc-14/14.2.0-19/debian/libstdc%2B%2B.symbols/).
It preserves an existing override and removes its own file after calculation.
The installed package metadata and other dependency calculations stay intact.

The vendored PFFFT has x86, Arm NEON, and PowerPC AltiVec float
implementations, but no RISC-V V implementation. The riscv64 SIMD library
therefore relies on GCC vectorization of PFFFT's portable code and the other
EffeTune loops; it does not claim a native PFFFT RVV kernel.

Release libraries are normally compiled with GCC's `-O3`. GCC already
enables loop and SLP vectorization at that optimization level, so
`-ftree-vectorize` on the SIMD target is primarily an explicit policy marker.
The material differences are PFFFT's x86/NEON code and each tier's compiler
target. x86-64-v3 groups AVX, AVX2, FMA, BMI, and related features rather than
creating a library for every individual instruction extension. x86-64-v4
adds the AVX-512 feature-level group. Arm64 similarly has one architectural
NEON baseline and one scalable-vector SVE tier. armhf and riscv64 retain one
SIMD tier because the current implementation and package matrix do not
justify another independently dispatched library.

A loop-carried dependency, aliasing, control flow, or a scalar math-library
call can still prevent GCC from vectorizing an individual loop.
`-march=native` must not be used for distributed packages.

## Discovery and validation

PipeTune resolves each library only from:

1. the directory containing the running executable, for workspace builds; or
2. the executable-relative private installation directory, normally
   `/usr/lib/pipetune`.

It does not pass a bare soname to the dynamic loader and does not search a
generic plugin path. Before opening any SIMD library, PipeTune checks its
architecture requirement listed above. It then uses `RTLD_NOW | RTLD_LOCAL`
and validates:

- the complete required C ABI symbol set;
- the EffeTune DSP ABI version;
- the scalar/SIMD build flag;
- every kernel name and parameter-layout hash;
- each kernel's parameter-byte capacity; and
- every external-asset capacity.

EffeTune 2.23.0 ships DSP 1.22.0 with 122 kernels. The loader checks the full catalog as
well as ABI version 1. Just Intonation accepts two floats for the key and mode
(`0x876d86d8`). Its [native validation slot](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/modulation/just_intonation/kernel.cpp#L305-L311)
has a 16 MiB capacity at index 0. The loader verifies this capacity on every backend.
Playback needs no file for that slot. Only assets in the
[parameter definitions](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/modulation/just_intonation/params.json)
contribute to the external asset requirement.

MultiChannel Panel has 95 float parameters (`0xd3e936c3`), including 16 polarity switches.
Mode Swap (`0x32caacff`) and Swing (`0x378f6eda`) each take three floats.
Room Tuning Reverb (`0x96be6b1a`) takes seven and Speaker Virtualizer (`0x3d9c1632`) takes four.
Each of the latter two has a 32 MiB convolution slot.

Headphone EQ has two float parameters (hash `0xaf58b189`) and Distortion Correction has four
(`0x25d6dbd8`). Each has a 32 MiB asset slot. The 15Band PEQ master gain (`mg`) brings
its parameter count to 76 (`0x5b2fb687`). SoundFont Note Player has
21 float parameters with hash `0x3785c6ed`, including the saved `Classic` or `Event` detection mode
and the new `sp0` preset selector (default -1);
an omitted mode selects `Classic`. `Event` adds seven 20 ms analysis hops to
the reported latency, or about 140 ms.

Rhythm Analyzer accepts four floats with hash `0xf854c585`, including `dm`
(`band` by default or `drums`). Note Spectrogram accepts four floats with hash
`0xb8518943`, including chord/key detection `ck` (false by default). The generated
packers follow upstream coercion for omitted, valid, and invalid values.
Note Spectrogram remains excluded from preset execution even with `ck=true`.
`et_instance_stream_boundary` is marked app-internal upstream and is not part of
PipeTune's loader API. These contracts follow the [upstream metadata](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/bindings/generated/effects-v1.private.json)
and [ABI declarations](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/include/effetune/abi.h).

SoundFont Player has 15 floats with hash `0x98b0761b` and defaults to 256 voices.
Its tuning system (`tu`, 0–2) and key (`tk`, 0–23) default to equal temperament and C major.
Both players advertise a 1 GiB slot. SoundFont Player requires MIDI events and
is omitted from PipeTune presets with an unsupported-MIDI warning. The existing
Note Player supports SFZ only; SF2/SF3 loading remains outside this integration.

Live Audio Send and Receive each have zero floats and hash `0x811c9dc5`. PipeTune reports their
host-managed network transport as unavailable and processes local audio through the remaining effects.
[Upstream control plugins](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/control.md)

This count includes nine visualization-only analyzers excluded from preset
execution and does not mean every registered effect is available without
assets. Attack Tonal Balance, Bass Extender, Spatial Mapper, and TV Audio
Simulator need no external assets. Bass Management IIR also needs no asset;
PipeTune generates the necessary FIR assets for its Linear mode.
Spectrogram and Spectrum Analyzer include the upstream `hq` parameter in
their validated layouts even though PipeTune omits their execution.

Tonal Balance EQ, Rhythm Analyzer, Analog Meter, TV Audio Simulator,
Attack Tonal Balance, Adaptive Prediction, SoundFont Note Player, SoundFont Player,
Note Spectrogram, Vinyl Simulator, Tube Simulator, and Distortion Correction
use the same source-specific `-ffp-contract=off` policy
as the [upstream native build](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/CMakeLists.txt).
Artifact tests load every CPU-applicable private backend and compare all seven
Spatial Mapper and six TV Audio Simulator golden cases, including their input
stimuli and parameter events. Spatial Mapper's goldens originate from the
[promoted native implementation](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/spatial/spatial_mapper/golden/case-001.json);
independent preset tests also check routing, polarity, silence, and actual delay.
The same shared-library tests cover all nine Attack Tonal Balance, ten Bass
Extender, three Bass Management, and 104 changed saturation, Limiter, and MP3
goldens. Bass Management's Linear golden uses a synthetic IR; separate tests
compare generated coefficients and PCM with the official JavaScript design.
The Tonal Balance EQ, Rhythm Analyzer, and Analog Meter goldens include 6, 6,
and 6 cases. The sixth Analog Meter case follows EffeTune 2.14.0. Another 13
updated audio-reference cases cover AM Radio Simulator, Vinyl Artifacts,
Phaser, and Tube Simulator. Tonal and Rhythm also have preset tests that run
beyond initial measurement. They check actual correction/clicks, routing and
reset, and compare silence suspension with uninterrupted processing. Official tolerances are
retained for every case.

The existing references cover all 17 Adaptive Prediction and 11 Classic SoundFont
Note Player goldens, alongside the 18 Cassette Artifacts and 13 IR Reverb goldens.
Two EffeTune 2.15.0 Event references bring Note Player to 13 golden cases.
The two SoundFont Player preview cases use the main player's native preparation estimate.
The 2.18.0 reset references cover FIR Crossover, 5Band FIR PEQ, Group Delay EQ, Group Delay PEQ,
Room EQ, and Crosstalk Cancellation. A prepared filter applies its response from the first
sample after reset. The Room EQ PipeWire test compares that sample after idle suspension with
the filter's settled response on the same output device.
[Upstream Room EQ reset](https://github.com/Frieve-A/effetune/blob/v2.18.0/dsp/plugins/eq/room_eq/kernel.cpp)
The shared-backend tests also cover ten Chorus and nine FDN Reverb goldens,
long decays, subnormal inputs, and x86 MXCSR restoration on successful and
rejected renders.
SFZ banks and convolution assets use the same copy ABI as the product loader.
Independent asset-preparation tests compare C++ values and rendered PCM with
the pinned upstream JavaScript preparation, including Room EQ's three phase
modes. Headphone EQ tests compare the filter response and latency with the upstream designer.
Distortion Correction tests compare the selected speaker's output with the upstream time-domain reference.
Registered-source tests also exercise the decoder, cache, and live replacement.

The native ABI does not include the WASM-only
[`et_rhythm_analyzer_warm_up`](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/analyzer/rhythm_analyzer/kernel.cpp)
hook. Packages preserve the fdlibm attribution for Rhythm's atan/atan2 port
in `/usr/share/doc/pipetune/copyright`, following the
[upstream notice](https://github.com/Frieve-A/effetune/blob/v2.13.0/plugins/dsp/NOTICE.txt).

The scalar backend is mandatory. If it cannot be validated, a managed daemon
starts in pass-through mode and reports the error; a direct preset run fails.
For automatic SIMD selection, CPU-inapplicable upper tiers are skipped
silently. If a CPU-supported upper library is missing or fails validation,
PipeTune uses the next lower SIMD tier and reports the failed upper tier as a
fallback diagnostic. If no SIMD tier is usable, daemon startup uses scalar.
A pinned tier that is unavailable also falls back to scalar at startup. A
new live request for an unavailable pinned tier is rejected and is not
persisted.

## Selection and live switching

The shared startup configuration accepts:

```text
PIPETUNE_DSP_BACKEND=scalar
PIPETUNE_DSP_SIMD_VARIANT=auto
```

The backend value is exactly `scalar` or `simd`. The SIMD variant is exactly
`auto`, `baseline`, `x86-64-v3`, `x86-64-v4`, or `sve`; only
architecture-applicable values can become effective. An absent backend
assignment selects scalar, and an absent variant assignment selects `auto`.
Configuration reset restores those defaults. The CLI operations are:

```sh
pipetune dsp list
pipetune dsp list --json
pipetune dsp get
pipetune dsp get --json
pipetune dsp set scalar
pipetune dsp set simd
pipetune dsp set simd --variant baseline
pipetune dsp set simd --variant x86-64-v3
```

`list` and `get` require the daemon and report both library availability,
CPU requirements, configured and effective variants, fallback, and loader
diagnostics. A connected `set` rebuilds the active preset with the requested
library on the control thread, then atomically replaces the real-time pipeline.
Only a daemon-confirmed change is saved. A construction or daemon error keeps
the old pipeline and startup choice. Changing only the saved preference when
it resolves to the already-active concrete library does not rebuild the
pipeline.

The replacement creates fresh EffeTune instances, so filter histories, delay
lines, analyzer windows, and other DSP state reset. PipeTune retains its
external audio error and timing counters. It does not deliberately reconnect
PipeWire or insert silence for a backend-only change, but a discontinuity or
brief silence is allowed. Backend requests are rejected during a sample-rate
transition.

While bypass is active, changing the backend updates the configured/effective
choice without constructing an EffeTune pipeline. The choice is used by the
next preset load. If the daemon is unavailable, CLI and GTK first perform the
same local CPU, file, ABI, and catalog validation and then save a valid choice
for the next start.

A direct, non-persistent run can select a backend separately:

```sh
pipetune --preset /absolute/path/to/example.effetune_preset \
  --dsp-backend simd \
  --dsp-variant x86-64-v3
```

The GTK window exposes scalar, automatic SIMD, and applicable pinned tiers in
one **DSP backend** / **Native engine** drop-down. It displays the effective
variant, CPU requirement, fallback, and validation error.

Machine-readable status includes `configuredDspSimdVariant`,
`effectiveDspVariant`, and `availableDspVariants` in addition to the logical
configured and effective backend fields.

## Where SIMD can help

PFFFT acceleration and compiler auto-vectorization affect different DSP work:

| DSP work | Expected SIMD opportunity | Limiting factors |
| --- | --- | --- |
| Attack Tonal Balance, Spatial Mapper, Noise Reduction, Phase Select EQ, and spectral pitch/bandwidth processing | High, direct PFFFT consumers | Transform size, channel count, and non-FFT processing determine total cost |
| Spectrum Analyzer, Spectrogram, Note Spectrogram, and Pitch Meter FFTs | High within their kernels | PipeTune omits these analyzers from preset execution |
| Bass Management Linear, FIR Crossover, 5Band FIR PEQ, Group Delay EQ, and Group Delay PEQ design and convolution | High, direct PFFFT consumer | Design runs while loading or rebuilding the preset; steady-state convolution cost depends on taps and channels |
| IR Reverb and Room EQ convolution | High when an asset is available | Registered originals and measurements are prepared natively before activation |
| Large sample-independent transforms, buffer mixing, matrixing, and analyzer preparation | Medium to high auto-vectorization potential | Often memory-bandwidth limited; inexpensive nodes have little absolute cost |
| Pitch shifting and long window/ring-buffer operations | Medium, sometimes high aggregate potential | Wrap branches, square roots, interpolation, and state handling inhibit parts of each loop |
| Multiband split/combine, saturation, and dynamics | Medium aggregate potential | Filters and envelopes have sample-to-sample dependencies |
| Biquads, recursive delays, algorithmic reverbs, resonators, and modulation | Low to medium | Feedback state usually prevents vectorization across time; channels or modes may still be parallel |
| Volume, mute, polarity, simple routing, and meters | Technically vectorizable but usually low impact | Their scalar cost is already small |

Direct PFFFT consumers include the effects above, Pitch Shifter HQ, Bandwidth
Extender, the partitioned convolver, and the design-time FFT API. Attack Tonal
Balance uses [incremental PFFFT transforms](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/dynamics/attack_tonal_balance/kernel.cpp).
MP3 Codec Simulator's 2.11 [codec processing](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/lofi/mp3_codec_simulator/kernel.cpp)
has no direct PFFFT dependency; its performance depends on codec transforms,
resampling, and compiler optimization. Gains elsewhere can come from compiler
vectorization or instruction scheduling.

Telemetry-rate behavior is unchanged by this work. In particular, selecting
telemetry rate zero does not newly stop analyzer processing.

## Standard preset expectations

The following ranking is based on the enabled native nodes in the pinned
EffeTune standard presets. It predicts where measurement is most useful; it
is not a promised speedup.

| Expected opportunity | Standard presets | Reason |
| --- | --- | --- |
| Most direct PFFFT effect | `visualize/all_analyzers` | Contains both Spectrogram and Spectrum Analyzer |
| Strong compiler-vectorization candidate | `others/dsd_noise_listening` | Contains eight Pitch Shifter instances and long window operations |
| Moderate | `lofi/authentic_vinyl`, `lofi/vinyl`, `processor/fm_radio`, `spatial/live` | Multiband processing plus several per-sample stages |
| Moderate | `spkr_sim/vintage_full_range`, `4ch/rear_reverb` | Resonator/reverb work and, for the latter, four-channel processing |
| Low to moderate | `processor/bbe`, `amp_sim/tube_amp`, `others/karaoke`, `lofi/needle_drop`, `lofi/old_radio` | Stateful EQ, dynamics, saturation, or one pitch shifter |
| Usually low | `4ch/matrix`, `lofi/dsd_noise`, `lofi/old_r2r_dac`, `utils/bgm` | Mostly simple routing, gain, noise, or inexpensive stateful processing |

Preset parameters, sample rate, block size, channel count, CPU, compiler, and
thermal state can change the order. In particular, a high-cost recursive DSP
can dominate total time without being easy to vectorize, while a directly
accelerated FFT may run only periodically.

## Benchmarking

The developer build includes `pipetune-dsp-benchmark`. It discovers and
validates the same library family as PipeTune, then constructs an independent
pipeline for scalar and every SIMD variant usable on the current CPU. It
warms each pipeline and reverses their timing order on alternating blocks.
Input generation and buffer copies are outside the measured `process` call.
Pipeline construction and backend switching are not timed.

Build and run it in Release mode:

```sh
cmake -S . -B build/benchmark \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF
cmake --build build/benchmark --target pipetune-dsp-benchmark --parallel

./build/benchmark/pipetune-dsp-benchmark \
  --warmup-blocks 500 \
  --measure-blocks 5000 \
  --frames 256 \
  deps/effetune/presets/processor

./build/benchmark/pipetune-dsp-benchmark \
  --channels 4 \
  --warmup-blocks 500 \
  --measure-blocks 5000 \
  deps/effetune/presets/4ch
```

One preset file or any number of files and recursively searched directories
may be supplied. `--json` emits machine-readable results. `--sample-rate`,
`--channels`, and `--frames` should match the intended workload. Use
`--help` for all bounds and defaults.

The report gives each concrete variant's nanoseconds per frame and
`scalar / variant` speedup for every preset. JSON reports a top-level
`variants` array and a corresponding per-preset `variants` measurement array.
Each measurement also exposes an output checksum as a coarse diagnostic, but
checksums are not required to be bit-identical.

For decisions about another backend variant:

1. use a performance CPU governor and avoid unrelated load;
2. run the same Release binary several times, alternating test order;
3. compare medians across complete runs rather than one result;
4. test the real channel count, sample rate, and PipeWire block size; and
5. require a repeatable whole-preset improvement, not just a faster isolated
   loop.

Debug builds, virtual machines, emulation, and thermally throttled systems are
useful for correctness but not for selecting optimization policy.

## Denormal handling

Immediately before an active native pipeline is processed on x86, PipeTune
enables flush-to-zero and denormals-are-zero in the current audio thread's
MXCSR register while preserving its other control and status bits. Recursive
DSP can otherwise retain inaudible subnormal tails after input stops and spend
substantially more CPU time processing them. Bypass processing and non-x86
platforms are unchanged.

## Numerical verification

The complete test suite loads every architecture-applicable shared library,
checks its ABI and catalog, compares each CPU-runnable SIMD PFFFT impulse
transform with scalar within tolerance, and processes equivalent preset
pipelines through the runnable variants. It compares the actual packaged
libraries, including standalone Release builds, with EffeTune's official Auto
Leveler, Bluetooth SBC, Cassette Artifacts, Tape Artifacts, Vinyl Artifacts,
Click Remover, Clip Restorer, and Noise Reduction golden cases to preserve source-specific floating-point policy. It also runs
the existing EffeTune native DSP tests and JavaScript/native parity corpus.

These tests establish compatibility for covered inputs, not universal
floating-point identity. Scalar remains the recovery backend when a user or
platform encounters a SIMD-specific numerical or performance regression.
