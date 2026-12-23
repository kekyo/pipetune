# Details

## Effect channels

When an EffeTune 2.23.0 preset omits an effect's channel selection, the effect applies to the first two channels.
In mono mode (`pipetune --preset … --channels 1`), it applies to the sole channel.
To process three or more channels together, select `A` on an effect that supports all channels.
[EffeTune channel selection](https://github.com/Frieve-A/effetune/blob/v2.23.0/js/audio/dsp-pipeline-descriptor.js)

## FIR Crossover

[FIR Crossover](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/basics.md#fir-crossover)
splits stereo audio into two to four frequency bands, each on a separate stereo output pair.
Set the effect's channel selection (Ch) to All on a bus with an even number of channels from 4 to 16.
Selecting a single stereo pair passes the audio through unchanged with no added delay, even on a wider bus.
PipeTune skips the effect and displays a warning for mono or odd channel counts.

In EffeTune, the `Taps` setting selects the filter length in powers of two from 512 to 131,072.
Shorter filters reduce latency in Linear Phase mode. Longer filters give finer resolution at low frequencies.
When splitting bands, Linear Phase adds half the tap count to the `Latency` setting in frames.
Minimum Phase reports only the `Latency` setting. For example, at 96 kHz with 512 taps and
`Latency` set to 128, Linear Phase adds 384 frames (4 ms).

## Channel Divider

[Channel Divider](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/basics.md#channel-divider)
also sends each frequency band to a separate stereo pair. Two bands need four output channels,
three need six, and four need eight. Use F1 for two bands, F1 and F2 for three, and F1 through F3 for four.

When you change only the crossover frequencies in the remote editor or reload a preset with new frequencies,
echoes and reverb tails in other effects continue playing. PipeTune may rebuild the signal path if you also
change the band count, filter slopes, channel selection, or bus routing.

## MultiChannel Panel

[MultiChannel Panel](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/basics/multi_channel_panel/params.json)
lets you invert polarity independently for up to 16 channels.

## Just Intonation

Just intonation tunes the notes of a chord toward simple whole-number frequency ratios.
Switch the effect on and off during a sustained chord and listen for changes in beating.
`Mode` defaults to `Auto`. The effect preserves the original pitch until it detects the tonic and mode.
To set the key manually, select `Major` and `C` for C major or `Minor` and `A` for A minor.
[EffeTune settings](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/modulation.md#just-intonation)

Use a DSP sample rate of 48 or 96 kHz. Leave the channel selection at Stereo or select a pair such as channels 3 and 4.
Keep the default selection for mono. The effect adds 5,963 frames at 48 kHz or 11,956 frames at 96 kHz.
Allow about 124 ms for this delay when synchronizing audio with video.

If a warning mentions the sample rate, check PipeTune's current DSP rate.
In Automatic mode, playback continues without Just Intonation at other rates.
Tuning resumes when the rate returns to 48 or 96 kHz.
For a channel warning, check whether the preset selects All, Left, Right or a single channel number.
A skipped effect appears as Ignored and adds no delay.
[Supported rates and channels](https://github.com/Frieve-A/effetune/blob/v2.23.0/plugins/modulation/just_intonation.js#L10-L15)

## Mode Swap

[Mode Swap](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/modulation.md#mode-swap) switches between major and minor while preserving the tonic and rhythm.
Set `Input Mode` to `Auto` to detect the key. Choose `Minor Scale` when converting to minor.

[Supported rates](https://github.com/Frieve-A/effetune/blob/v2.23.0/plugins/modulation/mode_swap.js) are 44.1, 48, 88.2, 96, 176.4, 192, 352.8 and 384 kHz.
Use the default selection or a stereo pair. Keep the default for mono.
Latency is 11,264 frames (about 235 ms) at 48 kHz. Selecting All or a single channel bypasses Mode Swap.

## Swing

[Swing](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/modulation.md#swing) shifts notes between beats while preserving pitch and beat positions.
In PipeTune, Swing detects beats in its audio input. It runs independently of MIDI and Rhythm Analyzer.

[Supported rates](https://github.com/Frieve-A/effetune/blob/v2.23.0/plugins/modulation/swing.js) are 44.1, 48, 88.2, 96, 176.4 and 192 kHz.
Select a single channel, a stereo pair or All. At 48 kHz, Swing adds 13,440 frames (280 ms) of latency
even with all three sliders at 0%. Turn Swing off to remove the delay.

## Room Tuning Reverb

[Room Tuning Reverb](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/reverb.md#room-tuning-reverb) reproduces reflections and reverberation at the listening position in a room designed in EffeTune.
The sound reaching this position after a short pulse is the room's impulse response (IR).
Use EffeTune to design the room and create its IR. For playback on another PC, transfer the preset,
the [room IR](https://github.com/Frieve-A/effetune/blob/v2.23.0/js/ir-library/room-tuning-ir.js) registration and its 48 kHz stereo WAV file.

Select a stereo pair. PipeTune preserves the level difference between channels and the arrival times of reflections.
Processing adds 128 frames at 48 kHz or 382 frames at 96 kHz.
Saving changes to the reverb level in the remote editor preserves the room name, current or planned layout and IR reference.

## Speaker Virtualizer

[Speaker Virtualizer](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/spatial.md#speaker-virtualizer) reproduces the sound reaching both ears from two speakers over headphones.
The included [University of York measurements](https://github.com/Frieve-A/effetune/blob/v2.23.0/js/speaker-virtualizer/SADIE-II.NOTICE.txt)
cover 20 heads and five speaker angles. Adjust `Room` for the amount of reflection and `Room Decay` for the reverb time.

[Supported rates](https://github.com/Frieve-A/effetune/blob/v2.23.0/js/speaker-virtualizer/config.js) are 44.1, 48, 88.2, 96, 176.4 and 192 kHz.
Select a stereo pair. Default latency is 288 frames at 48 kHz and 448 frames at 96 kHz.
Even with `Latency` set to zero, sound travel time adds 160 frames at 48 kHz and 320 frames at 96 kHz.

If the rate or channel selection is unsupported, PipeTune skips the affected effect, displays the reason
and excludes its delay from compensation. Processing resumes when you restore supported settings.

## MD Simulator

[MD Simulator](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/lofi.md#md-simulator)
adds 3,026 frames of latency in SP mode and 3,154 in LP2 and LP4 at 48 kHz.
When you switch modes during playback, PipeTune aligns parallel audio paths and reports the new latency to PipeWire.
Check `dspLatencyFrames` in `pipetune --status` for the total preset delay in DSP frames.

## Presets with VST 3 or Audio Unit plug-ins

[VST 3](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/vst3.md) and
[Audio Unit](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/au.md) let EffeTune use external effects and instruments.
PipeTune skips these plug-ins, marks enabled ones as Ignored with a warning, and processes the surrounding effects in order.
You will hear neither the sound of an external instrument nor the changes made by an external effect.

The remote editor omits external plug-ins. You can edit the supported effects on either side individually.
PipeTune keeps the plug-ins' saved state on the host and leaves the original preset file unchanged.

## Presets with Live Audio Send or Receive

Live Audio Send and Live Audio Receive mark where EffeTune sends or receives network audio.
PipeTune processes local PipeWire input from the beginning of the preset. Effects on either side of a marker run in their saved order.
An active marker appears as Ignored with a warning that network audio transport is unavailable. Disabling the marker or its Section shows it as Off.
[EffeTune's Live Audio Send and Receive](https://github.com/Frieve-A/effetune/blob/v2.18.0/docs/plugins/control.md)

## Crosstalk Cancellation

PipeTune can apply EffeTune's Crosstalk Cancellation to stereo speaker playback.
In EffeTune, measure both speakers at each ear position, assign all four paths,
and save the preset. The two paths for each ear must belong to the same
single-point measurement. See the
[EffeTune instructions](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/plugins/spatial.md#crosstalk-cancellation).

PipeTune automatically reads `measurement-backups/<measurement-ID>.json`
beside EffeTune's saved preset collection. The directory is
`$XDG_CONFIG_HOME/effetune`, or `~/.config/effetune` when unset.
EffeTune 2.13.0 desktop automatically
[backs up measurements as JSON](https://github.com/Frieve-A/effetune/blob/v2.13.0/electron/measurement-backup-ipc.cjs)
there. When moving a preset to another computer, copy its referenced measurement
JSON files too. For browser measurements, export JSON including the impulse
responses and place it there using the original measurement ID as the filename.

The service watches referenced measurements for updates, deletion, and recovery,
even while GTK is closed, and rebuilds filters when the processing sample rate
changes. Missing or invalid measurements, or a non-stereo channel selection,
omit only this effect with a warning. Check that the backup contains impulse
responses and that the preset references the correct measurement IDs.
Use this effect at the measured listening position with speakers, not headphones.
Added latency is the selected Latency plus half the tap count, in samples.

## Spatial Mapper and TV Audio Simulator

[Spatial Mapper](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/spatial-mapper/index.md)
presets run with their saved Direct, Diffuse, and Residual routing matrices.
Transparent preserves the input with added delay: 2,560 frames at 48 kHz
(about 53 ms). The reported delay follows the processing sample rate.

For multichannel upmixing, select Ch = All in EffeTune and start PipeTune with
enough channels using `--channels`. The default is two channels, and loading
a preset does not change the stream width. A pair selection limits processing
to that pair. Check the output connections: PipeTune's six-channel order is
FL, FR, FC, LFE, RL, RR, while nine or more channels use AUX positions.
The 12-channel 7.1.4 preset therefore requires explicit output connections;
PipeTune does not automatically assign height speakers.

[TV Audio Simulator](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/tv-audio-simulator/index.md)
supports 44.1, 48, 88.2, 96, 176.4, 192, 352.8, and 384 kHz.
If Automatic negotiates an unsupported rate, select a supported fixed rate.
Select a mono channel or stereo pair to process; the
[upstream kernel](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/lofi/tv_audio_simulator/kernel.cpp)
processes only the first two channels of an All selection and leaves later
channels unchanged, without matching their delay. Use separate pair-selected
nodes when processing multiple pairs.

Broadcast Off leaves receiver noise enabled, and Mix = 0 retains the dry
path's delay. The default DSP silence policy, Ignore, keeps receiver noise
running on silent input. An explicit silence timeout fades and suspends it
until input resumes.

## Attack Tonal Balance and Bass Extender

[Attack Tonal Balance](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/attack-tonal-balance/index.md)
adjusts attack and tonal components. At 48 kHz it adds 5,120 frames (about
106.67 ms) of delay, including when both gains are 0 dB. Delay changes with
the processing rate. Turning both components off can leave residual sound;
use PipeTune bypass to restore the original audio path. High rates and many
channels increase processing cost.

[Bass Extender](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/saturation/bass_extender/kernel.cpp)
supports 44.1, 48, 88.2, 96, 176.4, and 192 kHz, with one or two selected
channels and no added processing latency. Stereo processing generates a
shared low-frequency component from the average of the two inputs. On a
wider stream, choose a mono channel or stereo pair; an All selection wider
than two channels is a load error. If Automatic selects an unsupported
rate, choose a supported fixed rate, such as 48 kHz.

## Tonal Balance EQ

[Tonal Balance EQ](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/tonal-balance-eq/index.md)
measures the music's spectrum and gradually corrects its tonal balance. Save
All, a style target, or Tilt and any Target Adjust bands in EffeTune, then
load the preset in PipeTune. Correction develops over time; compare after
about half a minute with the default averaging time. All selected channels
receive the same correction, with no added processing latency. Unselected
channels are unchanged.

Averaging Time = 100 (`at: 100`) means cumulative measurement since creation
or reset, rather than a 100-second window. Measurement Paused (`mp`) freezes
measurement while continuing to process audio with the established correction.
Amount = 0 or Range = 0 leaves the audio unchanged. Target Adjust reshapes
the desired balance; it is not an additional fixed EQ. The loudness make-up
can raise peaks. Reduce the following stage's gain or add a limiter if needed.
These behaviors follow the [upstream contract](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/eq/tonal_balance_eq/kernel.cpp).

## Rhythm Analyzer and silence suspension

[Rhythm Analyzer](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/rhythm-analyzer/index.md)
runs its analysis in PipeTune. Metronome Click (`ck`) defaults to off and
leaves PCM unchanged, but the analyzer still consumes processing time and
counts as an active DSP. With the click enabled, a steady beat produces
clicks after detection settles. Set Min BPM / Max BPM in EffeTune when the
detected beat is at half or twice the intended tempo.

Presets can include EffeTune 2.16.0's `dm` display setting, either `band` or
`drums`. Both preserve the same click behavior and reported latency; an omitted
setting selects `band`, following the [upstream parameters](https://github.com/Frieve-A/effetune/blob/v2.16.0/dsp/plugins/analyzer/rhythm_analyzer/params.json).

The same click is added to the first two selected channels, or one channel
for mono. With Ch = All on a wider stream, channels 3 onward stay unchanged;
choose a different pair to put the click there. Processing adds no reported
audio latency; beat detection itself takes time. Later effects also process
the click. PipeTune shows the preset entry and its state, without the upstream
analysis graphs. See the [channel and click contract](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/analyzer/rhythm_analyzer/kernel.cpp).

The supported rates are 8, 11.025, 16, 22.05, 24, 32, 44.1, 48, 88.2, 96,
176.4, 192, 352.8, and 384 kHz. At other rates, input passes through without
analysis or clicks. If Automatic selects another rate, choose a supported
fixed rate. These rates follow the [upstream rate filters](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/analyzer/rhythm_analyzer/rhythm_d_tables.h).

When Suspend DSP on silence is enabled, sustained silent input causes a fade,
reset, and suspension for these effects too. This clears Tonal's cumulative
measurement and Rhythm's beat detection, including when clicks are enabled.
They start measuring again when input returns. Turn silence suspension off
(Ignore in the CLI) to continue DSP calls through silent input without this
host reset. The effects retain their own rules for quiet input. Preset reloads,
sample-rate changes, and backend changes still start a new measurement even
when silence suspension is off.

Independently of PipeTune's suspension setting, EffeTune 2.13.0 clears Rhythm's
internal detection state after about one second of digital silence. The next
beat requires detection again, including with Ignore selected. See the
[upstream silence handling](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/analyzer/rhythm_analyzer/rd6_engine.h).

## Bass Management

[Bass Management](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/bass-management/index.md)
supports IIR and Linear presets. Select Ch = All and start PipeTune with
enough channels using `--channels` (1–16). Configure the input roles and
subwoofer destinations in EffeTune before saving the preset. A subwoofer
output cannot also be a Full Range or Managed main output. With subwoofer outputs enabled, each Managed or
LFE input needs a valid destination among the configured subwoofer outputs.
Invalid routes reject the load and preserve the previous live pipeline.

Check the physical output connections. Channel numbers in a preset do not
assign speakers automatically, and nine or more channels use AUX positions.
Multiple subwoofer destinations share an input equally (`1 / destination
count`). IIR adds no processing latency. Linear generates the required
filters from the preset without a separate IR file:

| Linear taps | Added delay | At 48 kHz |
| --- | --- | --- |
| 8,192 | 4,224 frames | 88 ms |
| 16,384 | 8,320 frames | about 173.33 ms |
| 32,768 | 16,512 frames | 344 ms |

Linear delay remains even when no subwoofer is configured. Filters are
regenerated after a sample-rate or backend change, and subwoofer output can
remain silent while the new filters prepare. Configurations exceeding the
32 MiB asset and processing-memory limit are rejected; PipeTune does not
reduce the tap count automatically. These conditions follow the
[upstream processing and asset contract](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/basics/bass_management/kernel.cpp).

## Oversampling and delay controls

Saturation, Dynamic Saturation, Exciter, Hard Clipping, Harmonic Distortion,
and Multiband Saturation support 1x, 2x, 4x, and 8x oversampling; Hard
Clipping also supports 16x. The default is 1x. Supported factors of 2x and
above add 64 frames, including the dry mix. Reloading a preset updates the
reported delay. See the
[upstream oversampling contract](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/include/effetune/dsp/oversampled_shaper.h).

Brickwall Limiter adds lookahead plus 64 frames with oversampling enabled.
Its 1x mode uses an approximate reciprocal calculation and may slightly
exceed the configured ceiling. PipeTune preserves that upstream audio;
select 2x or higher when the output samples must stay within the ceiling.
See the [Limiter implementation](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/dynamics/brickwall_limiter/kernel.cpp).

[Time Alignment](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/delay/time_alignment/kernel.cpp)
accepts up to 500 ms. This is an intentional speaker-alignment delay and is
not included in automatic host latency compensation.

## Adaptive Prediction and Cassette Artifacts

[Adaptive Prediction](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/adaptive-prediction-effect/index.md)
learns from the input and mixes the original, prediction, and residual. Select
one channel or a stereo pair; All with more than two channels is rejected.
Learning is independent for left and right and is not saved in the preset.
Reloading, changing rate/backend, or silence suspension resets the learned state.
With suspension disabled, processing continues according to the effect's Hold,
Freeze, and silence rules. Hold needs an already learned signal. The prediction
gap is not a reported audio latency.

[Cassette Artifacts](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/cassette-artifacts/index.md)
supports All, Encode Only, Encode + Artifacts, Artifacts + Decode, and Decode Only.
PipeTune uses the mode saved in EffeTune. Noise Reduction Off bypasses the Dolby
stages. A mode containing only those stages can therefore sound unchanged.
[Wow/Flutter](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/lofi/cassette_artifacts/params.json) simulates tape speed fluctuations up to 3%.

## Headphone EQ

Headphone EQ stores the headphone measurement and target curves in the preset.
Load both curves in EffeTune and save the preset to use the same correction in PipeTune.
A negative correction amount adds the headphone's deviation from the target to the signal.
Auto Headroom lowers the output to keep the filter's peak gain at or below 0 dB, including Target Adjust.
Supported sample rates are 44.1, 48, 88.2, 96, 176.4, and 192 kHz.
[EffeTune Headphone EQ](https://github.com/Frieve-A/effetune/blob/v2.19.0/docs/plugins/eq.md#headphone-eq)

## External assets

SoundFont Note Player, IR Reverb, Room Tuning Reverb, Room EQ, and Distortion Correction read the data registered by EffeTune
desktop under `$XDG_CONFIG_HOME/effetune`, or `~/.config/effetune` when the XDG
variable is unset. A preset contains references, so copying the preset alone
does not copy its instrument, IR, or measurement. Register the original data
in EffeTune desktop on the same account before loading the preset in PipeTune.
Browser-only libraries are not available to PipeTune.
An ARIA bank definition is an XML file that specifies variables and sample
locations for an SFZ instrument.

| Effect | Required saved data |
| --- | --- |
| SoundFont Note Player | `sfz-references.json`, its registered SFZ root, any ARIA bank definitions in use, included definitions, and referenced sample files |
| IR Reverb | `ir-library/index.json` and the single original or L/R original pair named in that index |
| Room Tuning Reverb | A registration in `ir-library/index.json` and the room's 48 kHz stereo WAV file |
| Room EQ | `measurement-backups/<id>.json`, including the selected channel response and, for Correction, every measurement point's IR |
| Distortion Correction | The fitted speaker model (`speakerModel`) saved in `measurement-backups/<id>.json` |

To use Distortion Correction, measure your speakers in EffeTune, select that measurement, and save the preset.
At sample rates of 44.1 kHz and above, PipeTune applies even- and odd-order correction to the selected channels.
Set either correction to Auto to use the measurement's decision for each speaker.
With no measurement selected, the effect passes audio through.
[EffeTune Distortion Correction](https://github.com/Frieve-A/effetune/blob/v2.19.0/docs/plugins/others.md#distortion-correction)

The layouts follow the upstream [instrument registration](https://github.com/Frieve-A/effetune/blob/v2.17.0/electron/sfz-library-ipc.js),
[IR library](https://github.com/Frieve-A/effetune/blob/v2.13.0/electron/ir-library-ipc.js),
and [measurement backups](https://github.com/Frieve-A/effetune/blob/v2.13.0/electron/measurement-backup-ipc.cjs).
PipeTune reads these originals without modifying EffeTune's library. Initial
preparation, playback, and cache regeneration use native code; neither Node.js,
the ffmpeg command, nor a running EffeTune/Electron process is required.

When an EffeTune 2.16.0 measurement backup includes optional distortion analysis
in `harmonicAnalysis`, Room EQ and Crosstalk Cancellation still derive correction
from the saved linear IRs. See the [upstream measurement format](https://github.com/Frieve-A/effetune/blob/v2.16.0/features/measurement/dataStorage.js).
Each backup can be at most 64 MiB, including optional data. If an updated file
exceeds that limit, reloading fails and the active preset stays in use.

Choose a measurement made with the effect pipeline bypassed for Room EQ or Crosstalk Cancellation.
EffeTune 2.18.0 records an `effectPipeline` field when the measurement signal passes through effects.
Room EQ rejects that measurement and keeps the active preset. Crosstalk Cancellation reports a warning and the other effects continue processing.
[Measuring with EffeTune](https://github.com/Frieve-A/effetune/blob/v2.18.0/docs/measurement.md#measuring-with-the-effect-pipeline)

When an active Room EQ filter resumes after DSP idle suspension, it applies correction from the first sample.
[EffeTune Room EQ](https://github.com/Frieve-A/effetune/blob/v2.18.0/dsp/plugins/eq/room_eq/kernel.cpp)

SoundFont Note Player is the new name for SFZ Note Player in EffeTune 2.17.0.
PipeTune uses existing SFZ instruments to play notes detected in the audio input.
SF2/SF3 instruments are not supported. Their presence in the registry does not
prevent loading an SFZ, but selecting one rejects the replacement and retains
the active audio processing.

PipeTune skips the MIDI-only SoundFont Player and shows a warning when it is enabled.
The tuning system and key added in EffeTune 2.20.0 apply only to that player.
Supported effects in the same preset continue processing.
See the [official plugin guide](https://github.com/Frieve-A/effetune/blob/v2.20.0/docs/plugins/others.md)
for the distinction between these plugins.

SFZ supports includes, inherited regions, loops, and envelopes. WAV, AIFF, and FLAC
mono/stereo samples are supported. When the registered instrument library has
an ARIA bank definition, PipeTune applies definitions such as `$sample_dir` to
the SFZ. The SFZ file, its includes, and ARIA XML use valid UTF-8 first and
fall back to Windows-1252 for invalid bytes. `*sine`, `*saw`, `*square`,
`*triangle`, `*tri`, `*noise`, and `*silence`
generate samples without an external audio file. `*noise` uses 2.17.0's continuous
generator. Instruments using scripts, additional modulation opcodes, built-in
effects, embedded samples, or streaming directives are rejected with a diagnostic.
See the [official SFZ specification](https://github.com/Frieve-A/effetune/blob/v2.17.0/specifications/sfz/README.md)
for the upstream engine's wider feature set. Sample Shift (`ss`) selects a
sample up to six semitones away while preserving the output pitch.
Select `Classic` or `Event` with Detection Mode in EffeTune 2.17.0's SoundFont Note
Player settings, then save the preset. PipeTune uses the saved mode; a preset
without one uses `Classic`. `Event` uses confirmed note starts and ends to
control playback and adds about 140 ms of latency compared with `Classic`.
PipeTune includes that latency in automatic alignment with other audio paths.
Changing only the detection mode reuses the prepared instrument.
See [EffeTune 2.17.0's SoundFont Note Player settings](https://github.com/Frieve-A/effetune/blob/v2.17.0/plugins/others/sfz_note_player.js).

PipeTune's bank budget limits memory use per SFZ instrument and defaults to 256 MiB.
Select 64, 128, 256, 512, or 1,024 MiB in settings, use `--sfz-max-size MIB` for direct
runs or set `PIPETUNE_SFZ_MAX_SIZE_MIB` in the daemon configuration.
Raising the limit does not allocate that much memory at startup. An enabled SoundFont Note Player
with no instrument assigned uses only the memory needed by the player itself.

The budget includes instrument data and storage for playback preparation.
Requirements depend on the processing rate and channel count. All layers and
original files must fit. An oversized instrument fails to load. Layers are
never reduced to fit the budget, following
[EffeTune 2.17.0's capacity validation](https://github.com/Frieve-A/effetune/blob/v2.17.0/js/sfz/service.js).
Skipped regions, missing samples in a usable partial instrument, and adjustments
to out-of-range envelope times are reported on the active DSP. Sample paths must stay within
the registered root.

IR Reverb supports WAV/IRS, AIFF, FLAC, MP3, Ogg, and M4A originals decoded by the
installed FFmpeg libraries. It preserves channel order and supports independent
channels, true stereo, L/R pairs, Direct Cut, Decay, Trim, and the saved convolution
mode. Original files and decoded PCM are each limited to 64 MiB, with at most
16 channels. The convolver has a 32 MiB working-size limit; truncation required
by that limit is reported. See the [upstream IR settings](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/ir-reverb/index.md).

Room EQ designs correction filters from measurements; it does not play the
measured room IR as a reverb. Minimum and Linear can use frequency-response-only
backups. Correction requires a complete IR set and supports direct phase,
low-frequency extension, reverb correction, Consensus, and Reference Point.
Shared and per-channel measurements follow the selected output range: for a
3/4 pair, the first two measurement slots apply to channels 3/4. A single-channel
selection uses the shared measurement. Empty per-channel slots fall back to the
shared measurement; an intentionally unassigned channel stays aligned with the
other channels. All above eight channels limits the effective filter to 65,536
taps. Reduced or unavailable phase/reverb correction is shown as an active
diagnostic, with its reason and effective amount. Gain and manual Delay are
retained; manual Delay is intentionally outside automatic latency compensation.
See the [upstream Room EQ settings](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/room-eq/index.md).

PipeTune caches prepared assets under `$XDG_CACHE_HOME/pipetune/assets-v1`, or
`~/.cache/pipetune/assets-v1`. The cache is rebuildable, capped at 2 GiB, and never
replaces the originals. Changes to originals or ARIA bank definitions and
missing-file restoration trigger
automatic reload. Damaged cache entries are regenerated; a cache write failure
does not prevent playback of a successfully prepared asset. If SFZ, IR Reverb, Room Tuning Reverb, Room EQ, or
Distortion Correction fails to reload, PipeTune keeps the active pipeline and reports the error. An unassigned
effect remains active with a diagnostic. Disabled nodes and disabled sections
do not load external files. Crosstalk Cancellation retains its existing behavior:
invalid measurements omit that node with a warning.

After an upgrade from 2.17.0 to 2.18.0, Room EQ regenerates each filter from its measurement on first use.
Subsequent loads reuse the filter. Registered SFZ instruments and IR Reverb can reuse their existing cache entries.

Large preparations and a replacement running alongside the old pipeline share
a native memory budget: 4 GiB on 64-bit systems and 1 GiB on 32-bit systems.
This is separate from the SFZ bank budget and is not a limit on total process
RSS. If preparation cannot fit, reduce the instrument budget, filter size, or
number of asset effects before retrying.

## Limitations

FIR Crossover, 5Band FIR PEQ, Group Delay EQ, and Group Delay PEQ are
supported. PipeTune regenerates their convolution coefficients from the preset
parameters and the active sample rate. [FIR Crossover](#fir-crossover) also depends on the channel selection.

Level Meter, Note Spectrogram, Pitch Meter, Oscilloscope, Spectrogram, Spectrum Analyzer,
Stereo Meter, Chroma Spiral, and Analog Meter are ignored without warnings. These nine
analyzers add no processing nodes,
latency, or transfers between buses. Effects that also change the sound remain
active even when they include a visualizer.
This also applies to Note Spectrogram presets with chord/key detection (`ck`) enabled.
