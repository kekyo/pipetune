# PipeTune

Engine and User Interface for Applied EffeTune DSP on a Linux Desktop

![PipeTune](./images/pipetune-120.png)

[![Project Status: Active – The project has reached a stable, usable state and is being actively developed.](https://www.repostatus.org/badges/latest/active.svg)](https://www.repostatus.org/#active)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)

---

[(Japanese language is here/日本語はこちら)](./README_ja.md)

> Please note that this English version of the document was machine-translated and then partially edited, so it may contain inaccuracies.
> We welcome pull requests to correct any errors in the text.

## What Is This?

[EffeTune](https://github.com/Frieve-A/effetune) is a sound filter application that allows you to apply a wide variety of DSP effects.
PipeTune ports EffeTune’s DSP engine to the Pipewire sound environment, making it easy to apply DSP effects in Debian/Ubuntu environments.

With this tool, you can easily set up and use sounds with custom DSP effects on your desktop at all times.
Simply configure your ambient sounds in EffeTune and save them as presets;
you can then immediately apply them in PipeTune to apply effects to all Linux sounds.
 
![PipeTune UI](./images/pipetune-ui.png)

### Features

- You can load EffeTune preset files to apply a DSP pipeline to the audio output of the entire Linux system.
- Loads standard and legacy EffeTune preset files with the `.effetune_preset` extension
  and applies the DSP pipeline to desktop audio.
- Uses the native EffeTune 2.23.0 DSP engine.
- [Mode Swap](docs/en/details.md#mode-swap) switches between major and minor. [Swing](docs/en/details.md#swing) shifts notes between beats.
  At 48 kHz, they add about 235 ms and 280 ms of latency respectively.
- [Room Tuning Reverb](docs/en/details.md#room-tuning-reverb) reproduces the sound of a room designed in EffeTune.
  The playback PC needs both the preset and the room's impulse response (IR).
- [Speaker Virtualizer](docs/en/details.md#speaker-virtualizer) reproduces a stereo speaker pair over headphones using the included measurements.
- [FIR Crossover](docs/en/details.md#fir-crossover) supports filters as short as 512 taps.
  Shorter filters reduce latency in linear phase mode.
- Adjusting only the crossover frequencies in [Channel Divider](docs/en/details.md#channel-divider)
  preserves echoes and reverb tails in other effects during playback.
- [Just Intonation](docs/en/details.md#just-intonation) adjusts chords toward pure intervals in the key of the song.
  It works at DSP rates of 48 and 96 kHz and adds about 124 ms of latency.
- Changing the recording mode in [MD Simulator](docs/en/details.md#md-simulator) during playback also adjusts the timing of the other channels.
- [Presets with VST 3 or Audio Unit plug-ins](docs/en/details.md#presets-with-vst-3-or-audio-unit-plug-ins) skip the external plug-ins.
  You can play and remotely edit the supported effects on either side.
- Headphone EQ corrects headphone frequency response using the measurement and target curves saved in the preset.
- Distortion Correction applies the speaker distortion correction measured in EffeTune to each selected channel.
- Presets containing Live Audio Send or Receive apply the effects on either side of the markers to local PipeWire audio.
  Each active marker reports that network audio transport is unavailable.
- Room EQ and Crosstalk Cancellation use measurements taken with the effect pipeline bypassed.
  [Measuring with EffeTune](https://github.com/Frieve-A/effetune/blob/v2.18.0/docs/measurement.md#measuring-with-the-effect-pipeline)
- SoundFont Note Player (formerly SFZ Note Player) loads SFZ instruments registered in EffeTune with ARIA bank definitions
  for variables and sample locations, generated waveforms, and semitone sample
  selection. The default memory limit is 256 MiB per instrument. You can raise it in settings for larger instruments.
- SoundFont Note Player uses the `Classic` or `Event` note detection mode saved in EffeTune.
- Automatically negotiates the sampling rate with the PipeWire graph, or computes the DSP at specified rates of 44.1, 48, 96, 192, or 384 kHz.
- You can choose Scalar for compatibility, select SIMD automatically, or pin an instruction set supported by your CPU.
- Automatically suspends DSP work after a selectable period of silent input while allowing effect tails to finish first.
- A GTK application that resides in the system tray allows you to manage various DSP states and settings.
- Operation is also possible via CLI commands.

### Supported systems

PipeTune requires PipeWire 1.0.5 or later in a desktop session managed by
WirePlumber and systemd user services. WirePlumber 0.4 and 0.5 are supported.

> Note: This applies to the standard Debian and Ubuntu distributions.
> It may also work on other distributions if they meet the system requirements.

Prebuilt Debian packages are published for:

| Distribution | Release | Architectures |
| :--- | :--- | :--- |
| Debian | trixie | amd64, i386, arm64, armhf, riscv64 |
| Ubuntu | 24.04 | amd64, arm64 |
| Ubuntu | 26.04 | amd64, arm64 |

---

## Download and install

Download the `.deb` matching your distribution, release, and architecture
from the [PipeTune GitHub Releases page](https://github.com/kekyo/pipetune/releases/).

Use the following command if you are unsure which package architecture to
download:

```sh
dpkg --print-architecture
```

Open a terminal in the directory containing the downloaded package. Make sure
that directory contains only the intended PipeTune package, then install it
with:

```sh
sudo apt install ./pipetune-*.deb
```

`apt` installs the package and its required runtime dependencies.

To verify that the installation succeeded, run:

```sh
pipetune --version
```

## Initial setup

Since PipeTune runs as a user-level daemon, setup is required once for each
desktop user after the package is installed. Double-clicking the PipeTune icon
in the GNOME application launcher, or launching it from another desktop
application menu, performs this setup automatically before the GTK application
connects to the daemon. This also covers a user launching PipeTune for the
first time when the package was installed earlier by someone else.

To perform the same setup explicitly, run this as the regular desktop user,
without `sudo`:

```sh
pipetune setup
```

`setup` checks the current user's managed files, setup version, and systemd
user service. If the integration is already current, it exits without
repeating setup. Otherwise it installs or repairs the integration and launches
PipeTune GTK in the system tray. Use `pipetune setup --force` (or the short
form `pipetune setup -f`) to repeat the setup operations unconditionally.

During an automatic first launch, the window displays setup progress and
keeps its controls read-only. If setup fails, PipeTune GTK opens the Action
Log with the diagnostic and sends a desktop notification when the window is
hidden. It still attempts to connect so an already-running daemon remains
usable.

![System tray](./images/system-tray.png)

Open the PipeTune settings window by double-clicking the system tray icon or
selecting `Open` from its menu.
PipeTune GTK starts hidden at desktop login and registers its icon when the
tray becomes available. If the tray later disappears without a replacement,
the settings window opens so you can still control PipeTune.

### Using a virtual output

Virtual output routing lets you select PipeTune in the desktop sound settings and choose the speaker or USB DAC in PipeTune. WirePlumber's standard configuration manages the devices, and physical outputs remain visible in the OS. Run this as your desktop user:

```sh
pipetune setup --virtual-output
```

When switching from the original routing, setup removes its previous audio configuration files. It leaves the current audio session and running PipeTune daemon in place, so playback continues through the original routing. To use virtual output routing, sign out of every desktop session for this user, then sign in again. If other sessions or a lingering user service keep the audio session alive, restart the PC. Ordinary `pipetune setup` calls and automatic setup through GTK retain the virtual output selection.

After the new routing starts, find the device's node name with `pipetune output list` and assign it with `pipetune output select 'NODE_NAME'`. This uses Multiple mode even for one device. Then choose `PipeTune Processed Audio` as the default in the desktop sound settings. Applications using the default output will play through the DSP. If PipeTune produces no sound, before assigning a device, or after returning to Single mode, choose a physical output in the desktop settings for direct playback.

The desktop controls each physical device's volume and mute. PipeTune does not force these values and leaves them in place when it exits. PipeTune's volume affects only audio sent through PipeTune. To try this routing without registering the service, run `pipetune daemon --virtual-output` in an audio session with the standard configuration.

## PipeTune settings window

The settings window opens on the `Status` tab. The left pane shows the
connection state, DSP load, and per-channel output levels on every tab.

![PipeTune UI Window](./images/pipetune-ui-window.png)

The `Status` tab has six sections. `System` and `Live Configuration` start
expanded. Click any heading to expand or collapse that section. For example,
open `Saved Configuration` to compare it with the live settings. Each heading
shows the number of items with warnings or errors even when collapsed.
PipeTune remembers which sections are open until the settings app exits.

Processing and rate settings take effect immediately in the running daemon.
Device configuration changes are edited together in a separate dialog and
applied on confirmation. The `Apply`
button confirms and saves the current state. The `Cancel` button, Escape, or
the title-bar close button restores the previous live state before hiding the
window.

The `Action Log` drawer at the bottom lets you review the history of
connections, previews, saves, and failures.

Use the `Enable DSP processing` switch under `Processing` to easily turn DSP
processing on or off (bypass mode).

The `DSP` page can also suspend DSP work automatically after continuous
silent input. Its duration control accepts 0.1 through 5.0 seconds in 0.1
second steps.

If the PipeTune daemon cannot be reached, the UI controls become read-only and
normal operation resumes after reconnection.

## Audio streams and PipeTune

PipeTune uses PipeWire to carry audio on Linux and WirePlumber to manage its
connections. The path through the DSP and the way you choose output devices
depend on the output mode.

### Single mode

The original routing starts in Single mode. Choose a physical output, such as
speakers or headphones, in the OS sound settings. PipeTune inserts DSP
processing into application audio before it reaches the selected output.

```mermaid
flowchart LR
    apps["Application audio"]
    input["PipeTune<br/>stereo input"]
    dsp["EffeTune DSP or bypass"]
    volume["Volume and mute of the<br/>OS-selected physical output"]
    device["Selected audio device"]

    apps --> input --> dsp --> volume --> device
```

In the original routing, the OS shows physical outputs and hides PipeTune's
internal input. Use the OS sound settings to change devices, volume, or mute.
Bypass skips DSP processing while keeping the same output path. In virtual
output routing, choose a physical output in the OS for direct playback in
Single mode. The virtual output remains visible, but Single mode does not use
PipeTune's device assignments.

### Multiple mode

In multiple mode, configure physical outputs and channel assignments in
PipeTune. The OS sound settings show two outputs that receive application audio:

- `PipeTune Processed Audio` accepts stereo audio. The EffeTune preset processes
  it and can create additional output channels.
- `PipeTune Direct Output` accepts the configured number of output channels.
  It bypasses PipeTune's DSP and sends each Ch to the output Ch with the same number.

Processed becomes the initial default when you first switch to Multiple mode
with the original routing. With virtual output routing, choose Processed in
the OS sound settings.
Choose Direct when an application supplies multichannel audio. Both inputs
can play simultaneously.

```mermaid
flowchart LR
    processed["PipeTune Processed Audio<br/>stereo input"]
    dsp["EffeTune DSP or bypass"]
    direct["PipeTune Direct Output<br/>multichannel input"]
    mix["PipeWire mix"]
    volume["PipeTune volume and mute"]
    mapping["PipeTune channel mapping"]
    devices["Selected audio devices"]

    processed --> dsp --> mix
    direct --> mix
    mix --> volume --> mapping --> devices
```

In the original routing, the OS volume and mute controls for Processed and
Direct are linked and apply once to all channels after mixing. In virtual
output routing, the OS also controls each physical device's volume and mute.
Application volume controls and the preset's Volume remain independently
adjustable in either routing.

In the original routing, selected physical outputs stay unmuted at an effective
gain of 1. This means the devices neither attenuate nor amplify the signal.
Use the shared OS volume to adjust overall loudness. Returning to Single mode
restores each physical output's original volume and mute. Virtual output
routing does not change the physical outputs' volume or mute.

Bypass skips DSP processing for Processed only and does not affect Direct.
Processed input uses Ch 1 and Ch 2; its other output channels are silent in
bypass. Stereo audio is not automatically copied to every device. Add a channel
routing plugin, such as Matrix, to the preset to create additional outputs.
The two inputs are added without automatic gain control, so the mixed peak
can exceed 0 dBFS, the maximum digital audio amplitude.

## Selecting an EffeTune DSP preset

When loading an EffeTune DSP preset into PipeTune, you can select from:

- EffeTune's standard DSP presets
- User presets saved by EffeTune for Linux AppImage
- An individual `*.effetune_preset` file

The user preset file saved by the Linux AppImage is located at
`$XDG_CONFIG_HOME/effetune/effetune_presets.json` (or
`~/.config/effetune/effetune_presets.json`).

Select a preset from the list or specify a file to preview it immediately in
the DSP.

While preset processing is active, PipeTune monitors the file used by the DSP.
An in-place edit or atomic replacement is loaded automatically. The new
pipeline is built completely before activation; if reading, parsing, or DSP
construction fails, the currently running pipeline remains active and the
error is shown in runtime status. A later valid update is retried
automatically. When the active choice is a preset saved by EffeTune, the
settings application refreshes its private standalone snapshot after the
corresponding entry changes, which triggers the same daemon-side reload.

From the CLI, you can specify either a preset file path or bypass mode:

```sh
pipetune setup --preset /absolute/path/to/example.effetune_preset
pipetune bypass
```

## Output panel

Use the `Output` tab to change the output mode. In multiple mode, it also
shows the channel assignments for each device.

![PipeTune output panel](./images/pipetune-output.png)

### Level meters

The meters sit below the DSP load bar in the left pane. Matching channel
numbers line up vertically. When space is tight, hover over a bar to see
its numeric value.

The upper `DSP output levels` meters show each channel's peak after preset
processing. These values are measured before the original routing's shared
volume or the virtual output routing's physical device volume. You can check
DSP output even when the OS is muted. Direct input is
not included in these meters.

In multiple mode, `Mixed output levels` appear below the DSP meters as soon
as measurements arrive. These show the combined
Processed and Direct signals. In the original routing, they measure after the
shared volume and mute; in virtual output routing, they measure before physical
device volume and mute. Use these meters to check the signal when only Direct
is playing.

Levels are measured in dBFS, where 0 is the maximum digital audio amplitude.
Bars cover −60 through 0 dBFS. The numeric readouts and tooltips also show
values outside that range.

| Display | Meaning |
| :--- | :--- |
| `−∞` | Silence |
| `—` | Measurement unavailable, or daemon disconnected |
| Yellow bar | Peak at or above −6 dBFS and below 0 dBFS |
| Red bar | Peak at or above 0 dBFS |

The `DSP output levels` channel count is inferred when the preset loads, from
Matrix and Spatial Mapper routes, crossover band counts, channel selections,
and other preset settings. Reloading updates the count; signal activity during
playback does not. Meters follow Ch order and show the same count in single and
multiple modes. For example, a four-channel preset generates and measures all
four channels in single mode, including unassigned Ch 3 and 4. Bypass shows two
meters. `Mixed output levels` shows the number of output channels configured
in multiple mode.

Both sets of meters measure audio before device volume. They do not reflect
device mute or connection state and include unassigned channels. If the meters
move but you hear no sound, check device connections and channel assignments too.

### Output mode and device list

`Output mode` switches between single mode, where the OS selects the output,
and multiple mode, where you configure outputs in PipeTune. Switching from
single to multiple mode opens the device configuration dialog first. Output
does not change until you confirm that configuration; canceling keeps single
mode active. Returning to single mode retains the multiple-mode assignments.

In multiple mode, the list shows the applied configuration.

| Column | Contents |
| :--- | :--- |
| `Device name` | Device registered for output |
| `State` | Connection state, such as connected, not connected, or disabled |
| `Channels` | Ch numbers assigned to that device |

Devices appear in ascending order of their lowest assigned Ch number, and each
device's numbers are also listed in ascending order. This display order does
not change the assignments. Disabled or disconnected devices retain their
Ch numbers; their audio is not redirected to other devices. To edit the
assignments, open `Device configuration…` below the list.

## Choosing audio outputs

EffeTune supports multichannel output in addition to standard two-channel
stereo. In PipeTune's multiple mode, each output Ch can be assigned to a
physical channel on any audio device.

### Device configuration dialog

Open `Device configuration…` on the `Output` page to register devices and
edit channel assignments.

Select a device in the dialog's upper list to display its settings below. Use `Add device…` to choose a connected device, then `Add` to register it. Clearing `Use this device` disables it while retaining its registration and Ch numbers. Choose each physical channel's `EffeTune output` number and enter an optional purpose label. Moving a number also moves the intervening assignments.

To exchange hardware, select the existing device and choose `Replace with another device…`. Choose its replacement and click `Replace` to retain the original Ch numbers, purpose labels, and enabled state. If the replacement has fewer physical channels, the removed channels' numbers and labels remain under `Unassigned channels`. Additional channels append after the existing numbers.

Use `Remove from configuration` to forget a device, whether connected or disconnected. Other devices keep their Ch numbers. Removed channels in the middle retain their numbers and purpose labels as unassigned slots. Consecutive removed channels at the end are trimmed, while previously unassigned channels remain.

Use `Remove unused channels` to remove all unassigned channels and their labels, closing the numbering gaps while preserving the order of the remaining assignments. Channels assigned to disabled devices remain. Review the displayed changes to the output channel count and Ch numbers, and check the preset's assignments before applying the configuration. The limit is sixteen channels, including unassigned slots.

`Output profile` selects how the OS exposes a device's outputs; it is separate from an EffeTune processing preset. Supported devices offer profiles that preserve the input settings. If a profile's channel layout has not been observed yet, confirming the configuration discovers its actual outputs. A mismatch restores the previous configuration and displays an error. Choose the discovered output through `Replace with another device…`, review its channels, and confirm again.

Editing the dialog does not change playback or OS profiles. `Apply configuration` applies the completed configuration once, without saving it. The dialog's Cancel, Escape, and close action discard its edits. Confirming an unchanged configuration does not rebuild the outputs.

The main window's `Apply` saves the confirmed settings without applying the outputs again. Its `Cancel` restores the output configuration and profiles captured when the main window opened or last saved. Failed changes keep the draft and diagnostic visible. If a preset cannot handle the new channel count, cancel the device dialog, select a compatible preset or Bypass in the main window, and try the configuration again. Reconnecting never submits a pending device draft automatically. If another application changes the settings, cancel the device dialog and reopen the main window to review the current state.

The selected device's details display its reported mute and gain levels. In
the original routing, these are separate from the OS shared volume.
If the gain varies by channel, the minimum and maximum values are shown.
These are read-only; unreported control values or unconnected devices are displayed as “Unknown.”
Hover your mouse over a value to view its description.

For devices selected in multi-mode, the audio path’s operational status and an “Estimated Compensation Amount” are also displayed.
If latency information cannot be obtained even while the device is active, the compensation amount is displayed as “Unknown.”
The estimate is calculated based on the reported output delay and does not represent the actual measured compensation buffer size or audio arrival time.

### CLI controls

You can check the audio outputs available in the current PipeWire session, their valid profiles, and the positions of all channels.

```sh
pipetune output list
pipetune output list --json
```

The command works while the PipeTune daemon is stopped and leaves routing,
profiles, and volume unchanged. Internal PipeTune nodes and audio inputs are
excluded.

The JSON includes device identity separately from the temporary
PipeWire node ID, plus a diagnostic for layouts that cannot be selected, such as outputs exceeding the sixteen-channel DSP limit.

In the original routing, Single mode keeps physical output selection in the OS
and hides PipeTune's internal outputs. In virtual output routing, choose a
physical output for direct playback in Single mode. The virtual output remains
visible.
Multiple mode shows both `PipeTune Processed Audio` and `PipeTune Direct
Output` as OS outputs. Processed is the initial default in the original
routing; choose it explicitly in virtual output routing. If you later select
Direct in the OS while using the original routing, that choice is respected
across mode switches and PipeTune restarts. Both inputs can play simultaneously. Choose their physical output
devices in PipeTune's `Output` page or with the commands below.

Input device selection and controls remain available in both
modes. To use multiple devices, select their node names from `output list`:

```sh
pipetune output select 'NODE_NAME_A' 'NODE_NAME_B'
pipetune output get
pipetune output get --json
pipetune output mode single
pipetune output mode multiple
```

`select` enables multiple mode and assigns every channel in each selected
output's current profile. The initial order determines the EffeTune Ch numbers.
Later selections preserve those numbers and labels: deselected outputs keep
their slots, and new outputs are appended. The sixteen-channel limit includes
reserved slots. Switching to single mode retains the multiple-output choices.

In the original routing's Multiple mode, the OS volume and mute controls for
Processed and Direct are
linked. Either control applies the same volume once, after mixing the two
signals. Switching between inputs preserves the volume. Application volume,
per-application volume, and the preset's Volume remain available independently.
Simultaneous playback adds the signals without automatic gain control.

In the original routing, selected physical outputs stay unmuted at an effective
gain of 1 for controls
exposed by PipeWire. This removes hidden device attenuation so the shared OS
volume controls all outputs. Deselecting a device, returning to single mode,
or stopping the daemon restores each device's original volume and mute.
If applying or restoring a volume cannot be confirmed, an error identifies
the affected output. In virtual output routing, PipeTune leaves each physical
device's volume and mute unchanged, including after the daemon exits.

In the original routing, a new daemon restores the saved shared volume and
mute. If no saved value
exists, it inherits the OS output volume and mute from before the switch.
Reconnection and WirePlumber restart preserve the running shared volume.

`get` shows the live mode and a table linking each final EffeTune channel to its
device, device channel, profile, presence, and optional purpose label. A missing
device keeps its assignments; its channels are not redirected to another
output. Other selected devices continue playing, and a returning device resumes
its saved channels. Rebuilding the output paths can cause a short fade or dropout.
Even if every selected device disappears, multiple mode and its assignments remain
active. Presence describes matching hardware, not measured audio transport or
delay compensation. A changed profile or ambiguous identity pauses only the
affected output until the saved configuration matches again or you explicitly
reassign it.

`get` also shows each available device's reported mute, scalar gain, and channel
gains in dB. In the original routing, these are separate from the OS shared
volume. `0.0 dB` is unity gain and
`-inf dB` is silence; `unknown` means the device has not reported that control.
The JSON response retains linear gains in `outputVolumes`. These are device
reports, not measurements of the sound leaving the speakers.

In multiple mode, `get` also shows each selected output's path activity and
estimated compensation in milliseconds. The estimate uses reported downstream
latency and the actual graph clock. It is separate from the internal compensation
buffer size and acoustic arrival time. `unknown` means a current timing basis is
unavailable, for example during reconnection or when the server does not expose
its graph clock. JSON clients receive these observations in `outputTimings`;
latency and compensation values are nanoseconds, with `null` for unavailable values.

Processed input remains stereo on Ch 1 and Ch 2. Use the EffeTune preset to
create additional outputs, for example with Matrix. Bypass leaves its extra
channels silent. PipeTune does not automatically copy stereo audio to every
device.

Direct input exposes the number of output channels configured in multiple
mode. It sends each Direct Ch to the corresponding output Ch without PipeTune
DSP, so you can play multichannel audio prepared in an app such as EffeTune.
Unassigned channels and disabled outputs remain inaudible. When both inputs
play, the summed peak can exceed 0 dBFS.

For explicit reassignment, slot ordering, or labels, `output set` accepts a
complete routing JSON object as one argument, for example
`pipetune output set "$(cat routing.json)"`. The object has the same format as
the `outputConfiguration` field from `output get --json`; pass that field,
not the whole status response.

Changes are applied to the running daemon and saved for future starts. If the
daemon is stopped, they are saved for its next start. A rejected or unconfirmed
live change is not saved. If saving fails after live application, PipeTune
attempts to restore the previous routing and reports whether restoration
succeeded. `--socket PATH` selects another daemon for `get`, `select`, `mode`,
and `set`; the three modifying commands also accept `--config PATH` for its
startup settings.

## Choosing the PCM rate

Configure the rate using `DSP sampling frequency` and `PipeWire enforcement`
in the PipeTune settings window. `Automatic` follows the rate negotiated by the
PipeWire graph. A fixed setting requests `44.1`, `48`, `96`, `192`, or `384`
kHz for both the Processed and Direct paths and the EffeTune engine. The rate
setting is shared in multiple mode. The status display shows the actual DSP
and graph rates.

- `Suggest` proposes the graph rate to PipeWire. PipeWire may accept it or
  choose a different graph rate to accommodate the audio streams.
- `Force` additionally asks PipeWire to maintain that rate.

Neither mode changes PipeWire's global clock configuration.
There is no setting to force bit depth. PipeTune processes audio internally as
32-bit floating point; the format used by an output device is negotiated when
it connects.

If the requested value cannot be applied, PipeTune remains connected and
continues DSP processing at the graph rate that was actually negotiated. An
unsuccessful `Force` request appears under `Errors` → `Sampling frequency` in
the `Status` tab.

The same information and controls are available from the CLI:

```sh
pipetune rate list
pipetune rate get
pipetune rate set automatic
pipetune rate set 192000 force
```

`rate list` lists `Automatic` and the five fixed rates. `rate get` reports the
configured policy and negotiated rates. While connected to the daemon,
`rate set` applies the change immediately and saves it only after the daemon
confirms success. If the daemon is unavailable, the setting is saved for its
next start.

Changing the rate may cause a brief period of silence while PipeTune rebuilds
the DSP and PipeWire streams.

## Choosing the native DSP backend

PipeTune lets you choose which CPU instruction set is used to compute the
EffeTune DSP. Select it from `Native backend` on the `DSP` page of the PipeTune
settings window.

- `Scalar` is the compatibility-oriented default. It is intended to reproduce
  EffeTune's computations as faithfully as possible.
- `SIMD (Auto)` automatically selects the highest validated implementation
  supported by the CPU.
- The same drop-down can also pin `baseline`, `x86-64-v3`, `x86-64-v4`, or
  `Arm64 SVE` where available on the target architecture.

> Note: The original EffeTune performs its computations using WebAssembly and
> WebAssembly SIMD, whereas PipeTune uses native CPU instructions. Therefore,
> very small numerical differences from EffeTune may occur. The project owner
> could not hear any difference.

The same information and controls are available from the CLI:

```sh
pipetune dsp list
pipetune dsp get
pipetune dsp set scalar
pipetune dsp set simd
pipetune dsp set simd --variant x86-64-v3
```

While connected to the daemon, `dsp set` rebuilds the current preset pipeline
with the new backend and saves the setting only after the daemon confirms
success.

DSP internal state is reset, so a discontinuity or brief silence during the
switch is expected. If the daemon is unavailable, a locally validated choice
is saved for its next start. If the configured SIMD backend fails its CPU
requirements or library validation at startup, PipeTune falls back to an
available lower SIMD tier or Scalar and reports the actual variant and reason
in the status display.

## Suspending DSP during silence

Turn on `Suspend DSP on silence` on the `DSP` page to avoid continuing
EffeTune calculations when an application, such as a paused browser video,
keeps sending silent PCM. `Silence duration` selects 0.1 through 5.0 seconds
in 0.1 second steps. Turning the switch off selects `ignore`, which is the
default and keeps processing silent input as before. The last selected
duration remains visible while the switch is off and is reused when it is
turned on again; the first selection is 1.0 second.

PipeTune checks the PCM after input sample-rate conversion. During the
selected silent interval it continues running the complete preset, so delay,
reverb, and generated effect output can finish. It then fades the result to
zero over 5 ms, resets the DSP state, emits zero PCM, and stops invoking
EffeTune. The first block containing any nonzero sample wakes the DSP and is
processed immediately. Effects that generate sound from otherwise silent
input, such as vinyl-noise simulations, are also stopped after the selected
interval when this option is enabled.

The `Status` tab keeps the preset processing mode unchanged and reports DSP
activity separately. While the silent interval is being processed it shows
`Draining`; after DSP work stops, the Load display shows `Suspended` instead
of a percentage.

The saved environment assignment is
`PIPETUNE_DSP_IDLE_TIMEOUT=ignore` or an integer number of milliseconds from
`100` through `5000` in `100` ms steps.

## Editing DSP from another device (experimental)

Open PipeTune’s settings on the playback PC and select Remote Control.

1. Under Network, select the IPv4 address on the same LAN as the device you will use to edit the DSP. The default port is 47300.
2. Turn on Allow remote control. The panel displays a pairing URL and a QR code.
3. On the other device, scan the QR code or open the copied URL in a browser. In the EffeTune desktop app, paste the URL into “Join another EffeTune”.

For EffeTune 2.16.0 on a LAN, use a private IPv4 address and choose a port other than 80 for HTTP or 443 for HTTPS. PipeTune’s default, 47300, works with either scheme. [EffeTune’s pairing URL validation](https://github.com/Frieve-A/effetune/blob/v2.16.0/electron/remote-client-window.cjs#L14-L54)

Gain, EQ and master bypass affect both desktop audio and network playback. The panel shows how many devices are connected. New URL disconnects them and issues a new pairing link. The switch takes effect immediately and stays on when you close the dialog. Turn it off to stop accepting connections. Each daemon starts with the switch off.

To start the same listener from the command line, run `pipetune remote enable 192.168.1.20`, substituting the IPv4 address of the playback PC.

Use `pipetune remote link` to show the link again. `pipetune remote rotate` disconnects paired devices and issues a new link. `pipetune remote disable` closes the listener. Live edits stay in memory until you save a preset in the remote editor.

The editor saves presets on the playback PC in `$XDG_CONFIG_HOME/pipetune/remote-presets.json`
or `~/.config/pipetune/remote-presets.json` if `XDG_CONFIG_HOME` is unset.
The remote editor gives your saved copy priority over an EffeTune preset with the same name. The original stays unchanged.

Use HTTP on a trusted LAN. To serve HTTPS, select Use HTTPS and choose the PEM certificate and private key files before turning the switch on. From the command line, run `pipetune remote enable 192.168.1.20 47300 /path/to/cert.pem /path/to/key.pem` with a certificate valid for that IP address and trusted by each client.

## Playing music from another device (experimental)

On the playback computer, install MPD with its PipeWire output and upmpdcli. A controller such as EffeTune selects the track. upmpdcli accepts OpenHome or UPnP AV playback commands and the local MPD instance retrieves the audio. [upmpdcli downloads](https://www.lesbonscomptes.com/upmpdcli/pages/downloads.html) · [MPD PipeWire output](https://mpd.readthedocs.io/en/stable/plugins.html#pipewire)

After setting up PipeTune, prepare the receiver configuration in the same user session. The supplied profiles use local port 16600 for MPD.

```sh
player_config="${XDG_CONFIG_HOME:-$HOME/.config}/pipetune/player"
mkdir -p "$player_config" "$HOME/.local/state/pipetune/player" "${XDG_CACHE_HOME:-$HOME/.cache}/pipetune/player"
cp -n /usr/share/doc/pipetune/player/*.conf "$player_config/"
mpd --no-daemon "$player_config/mpd.conf"
```

Start the receiver in another terminal. Replace `enp3s0` with the interface on the controller's LAN. Set the device name in `upmpdcli.conf`.

```sh
export UPMPD_CACHEDIR="${XDG_CACHE_HOME:-$HOME/.cache}/pipetune/player"
flock --nonblock --no-fork --verbose "$UPMPD_CACHEDIR/renderer.lock" \
  upmpdcli -m 1 -i enp3s0 -c "${XDG_CONFIG_HOME:-$HOME/.config}/pipetune/player/upmpdcli.conf"
```

In EffeTune 2.16.0, select “PipeTune (UPnP AV)” as the player. Choose a track from the music library and use the pairing link to edit the DSP during playback. MPD targets the processed input, `pipetune_sink`, even when Direct is the OS default in multiple-output mode. The player's volume and mute controls affect only MPD.

OpenHome keeps the queue on the playback device and advances to the next track after the controller disconnects if the music server stays available. With EffeTune 2.16.0 and upmpdcli 1.9.17, an unchanged OpenHome queue triggers a refresh error and prevents track selection. UPnP AV track selection and playback were verified on Ubuntu 24.04.5 with MPD 0.23.14 and its PipeWire output. [EffeTune queue check](https://github.com/Frieve-A/effetune/blob/v2.16.0/electron/network-music-host.cjs#L291-L293) · [upmpdcli 1.9.17 source](https://www.lesbonscomptes.com/upmpdcli/downloads/upmpdcli-1.9.17.tar.gz)

Stop upmpdcli first, then MPD, with Ctrl+C in their respective terminals. To move the receiver to user services, stop the manual instances and reuse the same user account, profiles, state file and cache. An occupied MPD port or renderer lock prevents a second instance from starting.

## Resetting PipeTune configuration

`Restore Defaults` on the `Advanced` page of the PipeTune settings window
previews the following state without saving it:

- DSP changes to bypass mode
- PCM rate is `Automatic` and the PipeWire request is `Suggest`
- Native DSP backend is `Scalar`
- Automatic DSP suspension is `Ignore`

Use `Apply` to save the defaults or `Cancel` to restore the previous live
settings. This GTK operation does not restart the service.

You can also reset the configuration from the CLI:

```sh
pipetune config reset
pipetune config reset --yes
```

Without `--yes` (or `-y`), the CLI asks for confirmation. The configuration
file is completely replaced, so this command can also recover from a corrupted
configuration file.

A running user service is restarted immediately; a stopped service remains
stopped.

## Update or remove PipeTune

To update PipeTune, download a newer matching package from
[GitHub Releases](https://github.com/kekyo/pipetune/releases/) and install it
with the same `sudo apt install ./pipetune-*.deb` command.

Then launch PipeTune from the desktop application menu. It detects the updated
setup version and applies any required per-user changes. The equivalent manual
command is `pipetune setup` as the regular desktop user.

Before removing the package, undo its per-user integration as the desktop user:

```sh
pipetune unsetup
sudo apt remove pipetune
```

`pipetune unsetup` quits the GTK application, disables and stops the user
service, and removes PipeTune's WirePlumber configuration. It also creates a
per-user autostart mask to prevent the GTK application from starting
automatically. The startup preset selection is preserved.

Use `pipetune unsetup --purge` to also remove PipeTune's application
configuration.

With WirePlumber 0.4.17, restarting WirePlumber can leave an application's
existing audio stream silent, including streams using `stream.dont-remix=true`.
Reopen the application's audio output or restart that application. This also
occurs without PipeTune; the equivalent PipeTune playback test resumes on
WirePlumber 0.5.8. See the upstream audio adapter implementations for
[0.4.17](https://github.com/PipeWire/wireplumber/blob/0.4.17/modules/module-si-audio-adapter.c)
and [0.5.8](https://github.com/PipeWire/wireplumber/blob/0.5.8/modules/module-si-audio-adapter.c).

## Logs

View daemon logs with:

```sh
journalctl --user -u pipetune.service
```

---

## Limitations

- Network player functionality is not supported.
- SF2/SF3 instruments and MIDI performance are not supported.
- SoundFont Note Player `Event` adds about 140 ms of latency.

## More information

- [Detail information](docs/en/details.md)
- [Daemon operation and developer documentation](pipetune/README.md)
- [GTK application behavior](pipetune-gtk/README.md)
- [Native DSP backends and benchmarking](pipetune/docs/dsp-backends.md)

## License

Under MIT.

Packages also include FFmpeg audio libraries built as LGPL-2.1-or-later shared
libraries. Their license, corresponding source, build configuration, and
replacement instructions are installed under `share/doc/pipetune/ffmpeg`.
See [FFmpeg's licensing guidance](https://ffmpeg.org/legal.html).

---

## History

- 2.23.0
  - Updated the DSP engine to EffeTune 2.23.0. [Mode Swap](./docs/en/details.md#mode-swap) switches between major and minor while preserving the tonic. [Swing](./docs/en/details.md#swing) adjusts the timing of notes between beats without changing their pitch.
  - [Room Tuning Reverb](./docs/en/details.md#room-tuning-reverb) recreates the sound of a room designed in EffeTune. The playback PC needs both the preset and the room's saved impulse response.
  - [Speaker Virtualizer](./docs/en/details.md#speaker-virtualizer) uses the included measurements to recreate the sound of stereo speakers over headphones.
  - You can now save and reload presets in the [remote editor](#editing-dsp-from-another-device-experimental). PipeTune stores your edits separately, leaving the original EffeTune presets unchanged.
  - [Just Intonation](./docs/en/details.md#just-intonation) now detects the key automatically by default. [MultiChannel Panel](./docs/en/details.md#multichannel-panel) lets you invert polarity independently on up to 16 channels.
  - [Cassette Artifacts](./docs/en/details.md#adaptive-prediction-and-cassette-artifacts) now supports Wow/Flutter up to 3%. Tube Simulator now applies your settings immediately after a reset.
- 2.22.0
  - Updated the DSP engine to EffeTune 2.22.0. [FIR Crossover](./docs/en/details.md#fir-crossover) now supports filters with 512, 1,024, 2,048, or 4,096 taps for lower latency in Linear Phase mode.
  - Changing only the crossover frequencies in [Channel Divider](./docs/en/details.md#channel-divider) now preserves echoes and reverb tails in other effects, whether you edit remotely or reload a preset. Fixed a volume spike that could occur during rapid frequency changes.
- 2.21.0
  - Updated the DSP engine to EffeTune 2.21.0. [Just Intonation](./docs/en/details.md#just-intonation) tunes chords toward pure intervals in the key saved in the preset. At DSP sample rates other than 48 or 96 kHz, PipeTune skips this effect and keeps playing.
  - PipeTune now keeps channels in sync when you change the recording mode in [MD Simulator](./docs/en/details.md#md-simulator) or switch Just Intonation on or off during playback.
  - You can now remotely edit supported effects on either side of [VST 3 or Audio Unit plug-ins](./docs/en/details.md#presets-with-vst-3-or-audio-unit-plug-ins). PipeTune skips the external plug-ins and keeps their saved state on the host.
- 2.20.0
  - Updated the DSP engine to EffeTune 2.20.0. Effects with no [channel selection](./docs/en/details.md#effect-channels) now process the first two channels, or the only channel in mono mode.
  - During [remote DSP editing](#editing-dsp-from-another-device-experimental), PipeTune can now preserve echoes and reverb tails in unchanged effects when you reorder the chain or replace a single impulse response, filter, or SFZ instrument.
  - The [settings window](#pipetune-settings-window) now opens on the `Status` tab. You can expand sections independently to compare live and saved settings. Even when collapsed, each section shows how many items have warnings or errors.
  - The [output level meters](#level-meters) now stay visible below the DSP load bar on every tab. In multiple mode, the DSP and mixed levels for each channel line up vertically.
- 2.19.0
  - Added [virtual output routing](#using-a-virtual-output) with `pipetune setup --virtual-output`. You can select `PipeTune Processed Audio` in the desktop sound settings and choose your speakers or USB DAC in PipeTune. The desktop still controls each device's volume and mute.
  - Updated the DSP engine to EffeTune 2.19.0. PipeTune now applies the master gain saved in 15Band PEQ presets.
  - Added [Headphone EQ](./docs/en/details.md#headphone-eq) to correct headphone frequency response using the measurement and target curves saved in the preset. [Distortion Correction](./docs/en/details.md#external-assets) uses speaker measurements saved in EffeTune to correct distortion on each selected channel.
  - PipeTune now updates the system tray only when the icon, status, or tooltip changes.
- 2.18.1
  - Added experimental [remote DSP editing](#editing-dsp-from-another-device-experimental). Pair another device on the same LAN using a QR code or URL to adjust effects during playback. Edits leave the saved preset unchanged.
  - Included sample MPD and upmpdcli configurations for experimental [network playback](#playing-music-from-another-device-experimental). PipeTune processes music selected with an OpenHome or UPnP AV controller.
  - Updated to EffeTune 2.18.1. Presets with [Live Audio Send or Receive](./docs/en/details.md#presets-with-live-audio-send-or-receive) apply the surrounding effects to local audio without sending or receiving audio over the network.
  - Room EQ and Crosstalk Cancellation now require measurements taken with effects bypassed.
- 2.17.0
  - In [multiple mode](#multiple-mode), OS volume and mute now apply to all channels after mixing Processed and Direct audio. Switching back to single mode restores each device's previous volume and mute settings.
  - Existing SFZ instruments continue to work with SoundFont Note Player, formerly SFZ Note Player. PipeTune now reports an error if the complete instrument exceeds the configured memory limit.
- 2.16.0
  - Added support for Rhythm Analyzer presets saved with the `band` or `drums` display mode in EffeTune 2.16.0.
  - Room EQ and Crosstalk Cancellation now keep the active correction when an updated measurement file exceeds 64 MiB.
- 2.15.0
  - Added `PipeTune Direct Output` in multiple mode. This multichannel input bypasses the DSP and can play alongside audio processed by the preset.
  - Added a [device configuration dialog](#device-configuration-dialog) to apply device, profile, and channel changes together. New [level meters](#level-meters) show per-channel peaks after DSP processing and after mixing.
  - SFZ Note Player now uses the `Classic` or `Event` note detection mode saved in EffeTune.
- 2.14.0
  - Added support for ARIA bank definitions and generated waveforms in SFZ Note Player. Sample Shift selects a different sample in semitone steps while keeping the output pitch unchanged.
- 2.13.0
  - Added multiple mode. You can [assign up to 16 output channels across several devices](#choosing-audio-outputs) from the settings window or the command line.
  - SFZ Note Player, IR Reverb, and Room EQ can now load [instruments, impulse responses, and measurements](./docs/en/details.md#external-assets) registered in the EffeTune desktop app.
  - Raised the minimum PipeWire version to 1.0.5 and discontinued Debian bookworm packages.
- 2.12.0
  - Added support for Tonal Balance EQ and Rhythm Analyzer. Rhythm Analyzer can play a metronome click in time with the detected beat.
  - Fixed the preset list so it shows the selected preset when you reopen the settings window.
- 2.11.0
  - Added support for Attack Tonal Balance, Bass Extender, and both IIR and linear-phase [Bass Management](./docs/en/details.md#bass-management) presets.
  - The Processing page now shows whether each effect in the loaded preset is Enabled, Off, or Ignored.
- 2.10.0
  - Added support for Spatial Mapper and TV Audio Simulator. Spatial Mapper uses the channel routing saved in the preset.
- 2.9.0
  - Fixed FIR Crossover to follow the preset's channel selection. A selected stereo pair passes through unchanged with no added delay.
  - Restored the tray icon after desktop panel restarts. If the tray disappears entirely, PipeTune opens the settings window.
- 2.8.0
  - Added [Crosstalk Cancellation](./docs/en/details.md#crosstalk-cancellation) for stereo speakers. PipeTune automatically reloads the measurements when you update them in EffeTune.
- 2.7.0
  - Added support for FIR Crossover, 5Band FIR PEQ, Group Delay EQ, and Group Delay PEQ. PipeTune generates their filters from the preset settings and the active sample rate.
  - Raised the channel limit from 8 to 16 when running PipeTune directly from the command line.
- 2.6.0
  - Added support for MD Simulator and the left/right balance control in Phase Select EQ.
- 2.5.0
  - Added an option to [suspend DSP during silence](#suspending-dsp-during-silence). The delay before suspension allows effect tails to play out. Processing resumes as soon as audio returns.
  - Added support for nine new EffeTune effects, including Chorus, Phaser, and Pitch Shifter HQ. PipeTune now reports processing latency to PipeWire.
- 2.4.0
  - Initial release for Linux desktops. Apply EffeTune presets to PipeWire audio from the GTK tray app or the command line. PipeTune automatically reloads the active preset when it changes.
