/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#ifndef PIPETUNE_GTK_MAIN_WINDOW_H
#define PIPETUNE_GTK_MAIN_WINDOW_H

#include "pipetune/preset_entry.h"
#include "pipetune/output_configuration.h"
#include "output-level-meter.h"

#include <gtk/gtk.h>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pipetune_gtk {

/**
 * Renders configured outputs in ascending channel order without changing routing.
 * @param view Three-column output overview.
 * @param configuration Confirmed or locally edited output assignments.
 * @param inventory Current physical output descriptions.
 * @param inventoryReady Whether device enumeration has completed.
 * @param inventoryError Device enumeration diagnostic, empty on success.
 */
void renderOutputOverview(GtkWidget *view,
    const pipetune::OutputConfiguration &configuration,
    std::span<const pipetune::AvailableOutput> inventory,
    bool inventoryReady, std::string_view inventoryError);

/**
 * Holds the GtkBuilder and widgets required by the main window controller.
 */
struct MainWindowUi {
  /** Builder retaining the embedded UI object graph. */
  GtkBuilder *builder = nullptr;
  /** Top-level application window. */
  GtkWidget *window = nullptr;
  /** Header-bar close action routed through transaction rollback. */
  GtkWidget *closeButton = nullptr;
  /** Persistent status pane beside every settings page. */
  GtkWidget *persistentStatusPane = nullptr;
  /** Settings pane containing the page switcher and stack. */
  GtkWidget *settingsPane = nullptr;
  /** Resizable divider between status and settings panes. */
  GtkWidget *mainPaned = nullptr;
  /** Settings page switcher. */
  GtkWidget *settingsSwitcher = nullptr;
  /** Settings page stack. */
  GtkWidget *settingsStack = nullptr;
  /** Connection status image. */
  GtkWidget *statusImage = nullptr;
  /** Semantic status badge overlaid on the artwork. */
  GtkWidget *statusBadge = nullptr;
  /** Concise connection summary. */
  GtkWidget *connectionSummaryLabel = nullptr;
  /** DSP Load meter host aligned below the connection labels. */
  GtkWidget *statusLoadMeterBox = nullptr;
  /** Independently expandable groups on the Status page. */
  GtkWidget *statusList = nullptr;
  /** Enables preset processing or selects bypass. */
  GtkWidget *processingEnabledSwitch = nullptr;
  /** EffeTune standard and saved preset drop-down. */
  GtkWidget *presetCombo = nullptr;
  /** EffeTune preset file chooser. */
  GtkWidget *presetChooser = nullptr;
  /** Configuration section hidden until a preset has been loaded. */
  GtkWidget *presetConfigurationSection = nullptr;
  /** Read-only preset entry name and state columns. */
  GtkWidget *presetEntryView = nullptr;
  /** Last rendered entries, avoiding model replacement on telemetry updates. */
  std::optional<std::vector<pipetune::PresetEntry>> displayedPresetEntries = {};
  /** Live channel peaks displayed independently of editable output settings. */
  GtkWidget *outputLevelMeters = nullptr;
  /** Retained channel widgets, replaced only when the live width changes. */
  std::vector<OutputLevelMeterWidgets> outputLevelRows = {};
  /** Mixed Processed and Direct meter section, hidden until measurements arrive. */
  GtkWidget *mixedOutputSection = nullptr;
  /** Host for PCM peaks after the two public sinks are combined. */
  GtkWidget *mixedOutputMeters = nullptr;
  /** Retained widgets for the combined output channels. */
  std::vector<OutputLevelMeterWidgets> mixedOutputRows = {};
  /** OS-managed or explicitly selected physical output mode. */
  GtkWidget *outputModeCombo = nullptr;
  /** Explains which output choices are active in the selected mode. */
  GtkWidget *outputModeNotice = nullptr;
  /** Pending selection, enumeration, or selection-validation diagnostic. */
  GtkWidget *outputErrorLabel = nullptr;
  /** Registered outputs, selected independently from their enabled state. */
  GtkWidget *outputDeviceView = nullptr;
  /** Retained device editors, showing only the selected device. */
  GtkWidget *outputDeviceDetails = nullptr;
  /** Full name of the selected registered device. */
  GtkWidget *outputSelectedDeviceLabel = nullptr;
  /** Guidance when no device is registered in the draft. */
  GtkWidget *outputEmptyLabel = nullptr;
  /** Opens the unregistered device picker. */
  GtkWidget *outputAddButton = nullptr;
  /** Removes the selected device from the local draft. */
  GtkWidget *outputDeleteButton = nullptr;
  /** Explicitly removes unassigned channels and closes numbering gaps. */
  GtkWidget *outputCompactButton = nullptr;
  /** Opens the picker to retain channel assignments with another device. */
  GtkWidget *outputReplaceButton = nullptr;
  /** Inline picker shared by device addition and replacement. */
  GtkWidget *outputPickerBox = nullptr;
  /** Explains the pending addition or replacement. */
  GtkWidget *outputPickerNotice = nullptr;
  /** Available, nonduplicated physical output choices. */
  GtkWidget *outputAvailableCombo = nullptr;
  /** Accepts the chosen device into the local draft. */
  GtkWidget *outputChooseButton = nullptr;
  /** Closes the picker without changing the local draft. */
  GtkWidget *outputChooseCancelButton = nullptr;
  /** Preview of removals and channel renumbering before confirmation. */
  GtkWidget *outputChangeSummaryLabel = nullptr;
  /** Tree branch retaining slots left without a physical output. */
  GtkWidget *outputReservedExpander = nullptr;
  /** Channel editors within the reserved branch. */
  GtkWidget *outputReservedGrid = nullptr;
  /** Opens the output configuration editor without changing live settings. */
  GtkWidget *outputConfigureButton = nullptr;
  /** Device, connection state, and channel columns for the confirmed outputs. */
  GtkWidget *outputSummaryView = nullptr;
  /** Modal editor whose changes remain local until confirmation. */
  GtkWidget *outputConfigurationDialog = nullptr;
  /** Applies the complete output draft in one live operation. */
  GtkWidget *outputConfigurationApplyButton = nullptr;
  /** Discards a draft without changing the parent transaction. */
  GtkWidget *outputConfigurationCancelButton = nullptr;
  /** Last rendered settings; avoids replacing rows on telemetry updates. */
  std::optional<pipetune::OutputConfiguration> displayedOutputConfiguration = {};
  /** Last rendered inventory, also used to resolve a user's row selection. */
  std::vector<pipetune::AvailableOutput> displayedOutputs = {};
  /** Last rendered profile candidates, including layouts discovered on confirmation. */
  std::vector<pipetune::AvailableOutputProfile> displayedOutputProfiles = {};
  /** Last rendered inventory-completion flag. */
  bool displayedOutputInventoryReady = false;
  /** Last rendered enumeration diagnostic. */
  std::string displayedOutputInventoryError = {};
  /** Automatic or fixed DSP sample-rate drop-down. */
  GtkWidget *rateCombo = nullptr;
  /** PipeWire graph-rate suggestion or force drop-down. */
  GtkWidget *rateEnforcementCombo = nullptr;
  /** Scalar compatibility or SIMD acceleration backend drop-down. */
  GtkWidget *dspBackendCombo = nullptr;
  /** Enables automatic DSP suspension after continuous silence. */
  GtkWidget *dspIdleEnabledSwitch = nullptr;
  /** Selects the continuous-silence duration in seconds. */
  GtkWidget *dspIdleTimeoutSpin = nullptr;
  /** Supported presentation-language drop-down. */
  GtkWidget *languageCombo = nullptr;
  /** Inline notice that a restart is required to apply a language change. */
  GtkWidget *languageRestartNotice = nullptr;
  /** Restores the transaction to PipeTune defaults. */
  GtkWidget *restoreDefaultsButton = nullptr;
  /** PipeTune version and repository link. */
  GtkWidget *pipeTuneVersionLink = nullptr;
  /** EffeTune DSP version and repository link. */
  GtkWidget *effetuneVersionLink = nullptr;
  /** Opens or closes the action-log drawer. */
  GtkWidget *logToggleButton = nullptr;
  /** Action-log toggle caption. */
  GtkWidget *logToggleLabel = nullptr;
  /** Animated action-log drawer. */
  GtkWidget *logRevealer = nullptr;
  /** All, warning, or error log filter. */
  GtkWidget *logFilterCombo = nullptr;
  /** Copies visible log entries. */
  GtkWidget *logCopyButton = nullptr;
  /** Clears retained log entries. */
  GtkWidget *logClearButton = nullptr;
  /** Dynamic action history rows. */
  GtkWidget *logList = nullptr;
  /** Concise dialog transaction state. */
  GtkWidget *transactionStateLabel = nullptr;
  /** Rolls live changes back and hides the dialog. */
  GtkWidget *cancelButton = nullptr;
  /** Persists the complete confirmed settings snapshot. */
  GtkWidget *applyButton = nullptr;
};

/**
 * Captures presentation-only state retained across a GtkBuilder rebuild.
 */
struct MainWindowViewState {
  /** Stable GtkStack child name for the selected settings page. */
  std::string settingsPage;
  /** Horizontal status/settings pane divider position. */
  int mainPanedPosition;
  /** Whether the action-log drawer is expanded. */
  bool logVisible;
  /** Zero-based action-log filter selection. */
  int logFilter;
  /** Current window width in logical pixels. */
  int windowWidth;
  /** Current window height in logical pixels. */
  int windowHeight;
  /** Current window horizontal position. */
  int windowX;
  /** Current window vertical position. */
  int windowY;
  /** Whether the window is maximized. */
  bool maximized;
};

/**
 * Displays current output peaks, keeping unconfirmed drafts out of the meters.
 * @param ui Main window with the persistent meter widgets.
 * @param configuration Confirmed live configuration used for channel labels.
 * @param peaks Linear peaks in actual logical output order; empty if unavailable.
 * @param connected Whether measurements belong to the current daemon connection.
 */
void renderOutputLevels(MainWindowUi &ui,
    const pipetune::OutputConfiguration &configuration,
    std::span<const float> peaks, bool connected);

/**
 * Displays peaks after Processed and Direct are combined.
 * @param ui Main window with the persistent meter widgets.
 * @param configuration Confirmed live configuration used for channel labels.
 * @param peaks Linear peaks in combined output order; empty hides the section.
 * @param connected Whether measurements belong to the current daemon connection.
 */
void renderMixedOutputLevels(MainWindowUi &ui,
    const pipetune::OutputConfiguration &configuration,
    std::span<const float> peaks, bool connected);

/**
 * Builds the main window from the embedded GtkBuilder UI definition.
 *
 * Missing or incorrectly typed bundled objects are treated as fatal build
 * defects.
 *
 * @param application Application that owns the returned window.
 * @param pipeTuneVersion PipeTune package version shown in the status area.
 * @param effetuneDspVersion EffeTune DSP version shown in the status area.
 * @return Builder and borrowed widget pointers for the window controller.
 */
MainWindowUi createMainWindowUi(GtkApplication *application,
                                std::string_view pipeTuneVersion,
                                std::string_view effetuneDspVersion);

/**
 * Resolves the interaction timestamp used to present the main window.
 *
 * A supplied event timestamp is preserved. When no timestamp is available,
 * a fresh X server timestamp is requested from a realized X11 window so the
 * window manager can associate the presentation with the tray activation.
 *
 * @param window Main application window.
 * @param userInteractionTime Timestamp supplied by the activation source.
 * @return Supplied or freshly resolved timestamp, or no value when the
 * platform cannot provide one.
 */
std::optional<guint32> mainWindowPresentationTime(
    GtkWidget *window,
    std::optional<guint32> userInteractionTime) noexcept;

/**
 * Shows and presents the main window for a user interaction.
 *
 * @param ui UI state containing the main window.
 * @param userInteractionTime GDK timestamp captured from the interaction, or
 * no value when the source does not provide one.
 */
void presentMainWindow(const MainWindowUi &ui,
                       std::optional<guint32> userInteractionTime) noexcept;

/**
 * Shows or fully removes the action-log drawer from window allocation.
 *
 * @param ui Loaded main-window widgets.
 * @param visible True to reveal the drawer, false to collapse it to zero
 * height.
 */
void setLogDrawerVisible(const MainWindowUi &ui, bool visible) noexcept;

/**
 * Displays the loaded preset configuration independently of global bypass.
 *
 * @param ui Window widgets and the last rendered configuration.
 * @param entries Loaded entries in preset order, or no value before loading.
 */
void renderPresetConfiguration(
    MainWindowUi &ui,
    const std::optional<std::vector<pipetune::PresetEntry>> &entries);

/**
 * Captures state owned by the current main-window presentation.
 *
 * @param ui Loaded main-window widgets.
 * @return View state suitable for a replacement GtkBuilder presentation.
 */
MainWindowViewState
captureMainWindowViewState(const MainWindowUi &ui) noexcept;

/**
 * Restores presentation-only state after a GtkBuilder rebuild.
 *
 * @param ui Replacement main-window widgets.
 * @param state Previously captured view state.
 */
void restoreMainWindowViewState(
    const MainWindowUi &ui,
    const MainWindowViewState &state) noexcept;

/**
 * Destroys the main window and releases its GtkBuilder.
 *
 * @param ui UI state to release and reset.
 */
void destroyMainWindowUi(MainWindowUi &ui) noexcept;

} // namespace pipetune_gtk

#endif
