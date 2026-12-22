/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include "application-state.h"
#include "localization.h"
#include "main-window.h"
#include "status-model.h"

#include <gtk/gtk.h>

#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

static bool check(bool condition, std::string_view message) {
  if (!condition) {
    std::cerr << message << '\n';
  }
  return condition;
}

static bool approximately(double actual, double expected) {
  return std::abs(actual - expected) < 0.000001;
}

static bool checkWidgetTypes(const pipetune_gtk::MainWindowUi &ui) {
  return check(GTK_IS_BOX(gtk_builder_get_object(ui.builder, "outputLevelMeters")),
               "output channel meter host must exist in both output modes") &&
         check(GTK_IS_BOX(gtk_builder_get_object(ui.builder, "mixedOutputMeters")),
               "mixed output meter host must exist") &&
         check(gtk_widget_is_ancestor(ui.outputLevelMeters, ui.persistentStatusPane) &&
                   gtk_widget_is_ancestor(ui.mixedOutputMeters, ui.persistentStatusPane),
               "both sets of output meters must stay beside every page") &&
         check(GTK_IS_APPLICATION_WINDOW(ui.window),
               "main window type differs") &&
         check(GTK_IS_BUTTON(ui.closeButton),
               "close button type differs") &&
         check(GTK_IS_BOX(ui.persistentStatusPane),
               "persistent status pane type differs") &&
         check(GTK_IS_BOX(ui.settingsPane),
               "settings pane type differs") &&
         check(GTK_IS_STACK_SWITCHER(ui.settingsSwitcher),
               "settings switcher type differs") &&
         check(GTK_IS_STACK(ui.settingsStack),
               "settings stack type differs") &&
         check(GTK_IS_IMAGE(ui.statusImage),
               "status image type differs") &&
         check(GTK_IS_IMAGE(ui.statusBadge),
               "status badge type differs") &&
         check(GTK_IS_LABEL(ui.connectionSummaryLabel),
               "connection summary type differs") &&
         check(GTK_IS_BOX(ui.statusLoadMeterBox),
               "status Load meter host type differs") &&
         check(GTK_IS_BOX(ui.statusList),
               "status list type differs") &&
         check(GTK_IS_SWITCH(ui.processingEnabledSwitch),
               "processing switch type differs") &&
         check(GTK_IS_COMBO_BOX_TEXT(ui.presetCombo),
               "preset combo-box type differs") &&
         check(GTK_IS_FILE_CHOOSER_BUTTON(ui.presetChooser),
               "preset chooser type differs") &&
         check(GTK_IS_COMBO_BOX_TEXT(ui.rateCombo),
               "rate combo-box type differs") &&
         check(GTK_IS_COMBO_BOX_TEXT(ui.rateEnforcementCombo),
               "rate enforcement combo-box type differs") &&
         check(GTK_IS_COMBO_BOX_TEXT(ui.dspBackendCombo),
               "DSP backend combo-box type differs") &&
         check(GTK_IS_SWITCH(ui.dspIdleEnabledSwitch),
               "DSP idle switch type differs") &&
         check(GTK_IS_SPIN_BUTTON(ui.dspIdleTimeoutSpin),
               "DSP idle timeout spin-button type differs") &&
         check(GTK_IS_COMBO_BOX_TEXT(ui.languageCombo),
               "language combo-box type differs") &&
         check(GTK_IS_LABEL(ui.languageRestartNotice),
               "language restart notice type differs") &&
         check(GTK_IS_BUTTON(ui.restoreDefaultsButton),
               "restore-defaults button type differs") &&
         check(GTK_IS_LINK_BUTTON(ui.pipeTuneVersionLink),
               "PipeTune version link type differs") &&
         check(GTK_IS_LINK_BUTTON(ui.effetuneVersionLink),
               "EffeTune version link type differs") &&
         check(GTK_IS_TOGGLE_BUTTON(ui.logToggleButton),
               "log toggle type differs") &&
         check(GTK_IS_REVEALER(ui.logRevealer),
               "log revealer type differs") &&
         check(GTK_IS_COMBO_BOX_TEXT(ui.logFilterCombo),
               "log filter type differs") &&
         check(GTK_IS_BUTTON(ui.logCopyButton),
               "log copy button type differs") &&
         check(GTK_IS_BUTTON(ui.logClearButton),
               "log clear button type differs") &&
         check(GTK_IS_LIST_BOX(ui.logList),
               "log list type differs") &&
         check(GTK_IS_LABEL(ui.transactionStateLabel),
               "transaction state type differs") &&
         check(GTK_IS_BUTTON(ui.cancelButton),
               "cancel button type differs") &&
         check(GTK_IS_BUTTON(ui.applyButton),
               "global apply button type differs");
}

static bool checkDspIdleControls(
    const pipetune_gtk::MainWindowUi &ui) {
  auto *spin = GTK_SPIN_BUTTON(ui.dspIdleTimeoutSpin);
  auto *adjustment = gtk_spin_button_get_adjustment(spin);
  return check(
             approximately(gtk_adjustment_get_lower(adjustment), 0.1),
             "DSP idle timeout minimum differs") &&
         check(approximately(gtk_adjustment_get_upper(adjustment), 5.0),
               "DSP idle timeout maximum differs") &&
         check(
             approximately(gtk_adjustment_get_step_increment(adjustment),
                           0.1),
             "DSP idle timeout step differs") &&
         check(approximately(gtk_spin_button_get_value(spin), 1.0),
               "DSP idle timeout initial value differs") &&
         check(gtk_spin_button_get_digits(spin) == 1,
               "DSP idle timeout precision differs") &&
         check(gtk_spin_button_get_numeric(spin) != FALSE,
               "DSP idle timeout must accept numeric input only");
}

static bool checkVersionLinks(const pipetune_gtk::MainWindowUi &ui) {
  auto *pipeTuneObject =
      gtk_builder_get_object(ui.builder, "pipeTuneVersionLink");
  auto *effetuneObject =
      gtk_builder_get_object(ui.builder, "effetuneVersionLink");
  if (!check(GTK_IS_LINK_BUTTON(pipeTuneObject),
             "PipeTune version link is missing") ||
      !check(GTK_IS_LINK_BUTTON(effetuneObject),
             "EffeTune version link is missing")) {
    return false;
  }
  auto *pipeTuneLink = GTK_LINK_BUTTON(pipeTuneObject);
  auto *effetuneLink = GTK_LINK_BUTTON(effetuneObject);
  auto *pipeTuneParent = gtk_widget_get_parent(GTK_WIDGET(pipeTuneLink));
  auto *effetuneParent = gtk_widget_get_parent(GTK_WIDGET(effetuneLink));
  return check(pipeTuneParent == effetuneParent &&
                   GTK_IS_BOX(pipeTuneParent) &&
                   gtk_orientable_get_orientation(
                       GTK_ORIENTABLE(pipeTuneParent)) ==
                       GTK_ORIENTATION_VERTICAL,
               "version links must occupy separate rows") &&
         check(std::string_view(
                   gtk_button_get_label(GTK_BUTTON(pipeTuneLink))) ==
                   "PipeTune 1.2.3",
               "PipeTune version link text differs") &&
         check(std::string_view(
                   gtk_link_button_get_uri(pipeTuneLink)) ==
                   "https://github.com/kekyo/pipetune",
               "PipeTune repository link differs") &&
         check(std::string_view(
                   gtk_button_get_label(GTK_BUTTON(effetuneLink))) ==
                   "EffeTune DSP 4.5.6",
               "EffeTune version link text differs") &&
         check(std::string_view(
                   gtk_link_button_get_uri(effetuneLink)) ==
                   "https://github.com/Frieve-A/effetune",
               "EffeTune repository link differs");
}

static bool checkSettingsPages(const pipetune_gtk::MainWindowUi &ui) {
  auto *children =
      gtk_container_get_children(GTK_CONTAINER(ui.settingsStack));
  const auto count = g_list_length(children);
  auto *status = gtk_stack_get_child_by_name(GTK_STACK(ui.settingsStack), "status");
  const auto statusFirst = status != nullptr && children->data == status;
  g_list_free(children);
  return check(count == 7, "settings page count differs") &&
         check(statusFirst && gtk_widget_is_ancestor(ui.statusList, status),
               "status rows must be on the first page") &&
         check(gtk_stack_get_child_by_name(GTK_STACK(ui.settingsStack), "remote") != nullptr,
               "remote control settings page is missing") &&
         check(gtk_stack_get_child_by_name(GTK_STACK(ui.settingsStack), "output") != nullptr,
               "output configuration page is missing") &&
         check(gtk_stack_get_child_by_name(GTK_STACK(ui.settingsStack),
                                           "processing") != nullptr,
               "processing page is missing") &&
         check(gtk_stack_get_child_by_name(GTK_STACK(ui.settingsStack),
                                           "rate") != nullptr,
               "rate page is missing") &&
         check(gtk_stack_get_child_by_name(GTK_STACK(ui.settingsStack),
                                           "dsp") != nullptr,
               "DSP page is missing") &&
         check(gtk_stack_get_child_by_name(GTK_STACK(ui.settingsStack),
                                           "advanced") != nullptr,
               "advanced page is missing");
}

static bool checkOutputConfigurationDefaultAction(
    const pipetune_gtk::MainWindowUi &ui) {
  auto *defaultButton = gtk_window_get_default_widget(
      GTK_WINDOW(ui.outputConfigurationDialog));
  if (!check(defaultButton == ui.outputConfigurationCancelButton,
             "Enter in device configuration must select Cancel")) {
    return false;
  }
  auto response = gint{GTK_RESPONSE_NONE};
  const auto handler = g_signal_connect(
      ui.outputConfigurationDialog, "response",
      G_CALLBACK(+[](GtkDialog *, gint value, gpointer data) {
        *static_cast<gint *>(data) = value;
      }),
      &response);
  gtk_button_clicked(GTK_BUTTON(defaultButton));
  g_signal_handler_disconnect(ui.outputConfigurationDialog, handler);
  return check(response == GTK_RESPONSE_CANCEL,
               "the device configuration default must cancel without applying");
}

static bool checkOutputOverview(const pipetune_gtk::MainWindowUi &ui) {
  auto *view = GTK_WIDGET(gtk_builder_get_object(ui.builder, "outputSummaryView"));
  if (!check(GTK_IS_TREE_VIEW(view), "outputs must expose a device/state/channel table")) return false;
  const auto a = pipetune::OutputDeviceDescription{
      .identity = {"node", "a", "a", "", "", ""}, .name = "DAC A",
      .profile = "Stereo", .channelPositions = {"FL", "FR"}};
  auto b = a;
  b.identity.location = "b";
  b.name = "DAC B";
  const auto configuration = pipetune::OutputConfiguration{
      .mode = pipetune::OutputMode::multiple,
      .outputs = {{"b", false, b}, {"a", true, a}},
      .channels = {{"a", 0, "Left"}, {"b", 0, ""}, {"b", 1, ""}, {"a", 1, "Right"}}};
  const auto inventory = std::vector<pipetune::AvailableOutput>{{a, "dac-a", 1, 1}};
  pipetune_gtk::renderOutputOverview(view, configuration, inventory, true, {});
  auto *model = gtk_tree_view_get_model(GTK_TREE_VIEW(view));
  if (!check(gtk_tree_view_get_n_columns(GTK_TREE_VIEW(view)) == 3 &&
      gtk_tree_model_iter_n_children(model, nullptr) == 2,
      "output overview must retain disabled devices in three columns")) return false;
  const auto expected = std::array{
      std::array{"DAC A", "Connected", "Ch 1, Ch 4"},
      std::array{"DAC B", "Disabled · Not connected", "Ch 2, Ch 3"}};
  for (auto row = 0; row < 2; ++row) {
    auto iter = GtkTreeIter{};
    gtk_tree_model_iter_nth_child(model, &iter, nullptr, row);
    for (auto column = 0; column < 3; ++column) {
      auto *text = static_cast<gchar *>(nullptr);
      gtk_tree_model_get(model, &iter, column, &text, -1);
      const auto correct = text != nullptr && std::string_view(text) == expected[row][column];
      g_free(text);
      if (!check(correct, "outputs must sort by the lowest channel and list nonconsecutive channels")) return false;
    }
  }
  auto iter = GtkTreeIter{};
  gtk_tree_model_get_iter_first(model, &iter);
  auto *path = gtk_tree_model_get_path(model, &iter);
  auto *reference = gtk_tree_row_reference_new(model, path);
  gtk_tree_path_free(path);
  pipetune_gtk::renderOutputOverview(view, configuration, inventory, true, {});
  const auto retained = gtk_tree_row_reference_valid(reference) != FALSE;
  gtk_tree_row_reference_free(reference);
  if (!check(retained, "unchanged output status must preserve overview rows")) return false;
  pipetune_gtk::renderOutputOverview(view, configuration, {}, false, {});
  gtk_tree_model_get_iter_first(model, &iter);
  auto *state = static_cast<gchar *>(nullptr);
  gtk_tree_model_get(model, &iter, 1, &state, -1);
  const auto waiting = state != nullptr && std::string_view(state) == "Waiting for output devices…";
  g_free(state);
  return check(waiting, "incomplete enumeration must not appear connected");
}

static bool checkLanguageChoices(const pipetune_gtk::MainWindowUi &ui) {
  constexpr auto expected = std::array<std::string_view, 11>{
      "System default", "English", "العربية", "Español", "Français",
      "हिन्दी",          "日本語",  "한국어",  "Português", "Русский",
      "中文",
  };
  auto *model = gtk_combo_box_get_model(GTK_COMBO_BOX(ui.languageCombo));
  if (!check(gtk_tree_model_iter_n_children(model, nullptr) ==
                 static_cast<gint>(expected.size()),
             "language choice count differs")) {
    return false;
  }
  for (auto index = std::size_t{0}; index < expected.size(); ++index) {
    gtk_combo_box_set_active(GTK_COMBO_BOX(ui.languageCombo),
                             static_cast<gint>(index));
    auto *label = gtk_combo_box_text_get_active_text(
        GTK_COMBO_BOX_TEXT(ui.languageCombo));
    const auto matches =
        label != nullptr && std::string_view(label) == expected[index];
    g_free(label);
    if (!check(matches, "language choice label differs")) {
      return false;
    }
  }
  return true;
}

static bool checkRestoreDefaultsDescription(
    const pipetune_gtk::MainWindowUi &ui) {
  auto *objects = gtk_builder_get_objects(ui.builder);
  auto found = false;
  for (auto *item = objects; item != nullptr; item = item->next) {
    if (!GTK_IS_LABEL(item->data)) {
      continue;
    }
    const auto text = std::string_view(
        gtk_label_get_text(GTK_LABEL(item->data)));
    if (!text.starts_with("Choose bypass,")) {
      continue;
    }
    found = true;
    if (!check(
            text ==
                "Choose bypass, Automatic + Suggest, and Scalar + Auto SIMD.",
            "restore-defaults description differs")) {
      g_slist_free(objects);
      return false;
    }
  }
  g_slist_free(objects);
  return check(found, "restore-defaults description is missing");
}

static bool checkLoadMeterHost(const pipetune_gtk::MainWindowUi &ui) {
  auto *heading = GTK_WIDGET(
      gtk_builder_get_object(ui.builder, "statusHeadingLabel"));
  auto *host = ui.statusLoadMeterBox;
  if (!check(GTK_IS_LABEL(heading),
             "status heading label is missing") ||
      !check(GTK_IS_BOX(host), "status Load meter host is missing")) {
    return false;
  }
  auto *labelColumn = gtk_widget_get_parent(ui.connectionSummaryLabel);
  if (!check(labelColumn != nullptr && GTK_IS_BOX(labelColumn),
             "connection label column is missing") ||
      !check(gtk_widget_get_parent(heading) == labelColumn &&
                 gtk_widget_get_parent(host) == labelColumn,
             "status Load meter must share the connection label column")) {
    return false;
  }
  auto *children = gtk_container_get_children(GTK_CONTAINER(labelColumn));
  const auto headingPosition = g_list_index(children, heading);
  const auto summaryPosition =
      g_list_index(children, ui.connectionSummaryLabel);
  const auto hostPosition = g_list_index(children, host);
  g_list_free(children);
  return check(headingPosition >= 0 &&
                   summaryPosition > headingPosition &&
                   hostPosition > summaryPosition,
               "status Load meter must follow the connection summary");
}

static bool checkJapaneseMeasuredStatusLabels() {
  auto state = pipetune_gtk::initialApplicationState();
  state.connection = pipetune_gtk::ControlConnectionState::connected;
  state.hasRuntimeStatus = true;
  state.runtime.inputSampleRate = 48'000;
  state.dspTiming.hasAverage = true;
  state.dspTiming.nanosecondsPerFrame = 100.0;
  const auto sections = pipetune_gtk::buildStatusSections(
      state, pipetune::StartupConfig{}, 0);
  for (const auto &section : sections) {
    for (const auto &item : section.items) {
      if (item.id == "dsp.load") {
        return check(item.label == "負荷",
                     "measured DSP load label was not translated");
      }
    }
  }
  return check(false, "measured DSP load status is missing");
}

static bool checkPresetConfiguration(
    pipetune_gtk::MainWindowUi &ui,
    const std::array<const char *, 3> &expected) {
  if (!check(GTK_IS_TREE_VIEW(ui.presetEntryView),
             "Processing must include a preset configuration table")) {
    return false;
  }
  gtk_widget_show_all(ui.window);
  if (!check(gtk_widget_get_visible(ui.presetConfigurationSection) == FALSE,
             "no configuration list may appear before a preset is loaded")) {
    return false;
  }
  using State = pipetune::PresetEntryState;
  const auto entries = std::vector<pipetune::PresetEntry>{
      {"Volume", State::enabled}, {"Volume", State::off},
      {"Spectrum Analyzer", State::ignored}};
  pipetune_gtk::renderPresetConfiguration(ui, entries);
  auto *view = GTK_TREE_VIEW(ui.presetEntryView);
  auto *model = gtk_tree_view_get_model(view);
  if (!check(gtk_widget_get_visible(ui.presetConfigurationSection) != FALSE,
             "a loaded preset configuration must be visible") ||
      !check(gtk_tree_view_get_n_columns(view) == 2 &&
                 gtk_tree_model_iter_n_children(model, nullptr) == 3,
             "configuration must have name/state columns and every entry")) {
    return false;
  }
  for (auto index = std::size_t{0}; index < entries.size(); ++index) {
    auto iter = GtkTreeIter{};
    gtk_tree_model_iter_nth_child(model, &iter, nullptr, static_cast<int>(index));
    auto *name = static_cast<gchar *>(nullptr);
    auto *state = static_cast<gchar *>(nullptr);
    gtk_tree_model_get(model, &iter, 0, &name, 1, &state, -1);
    const auto correct = name != nullptr && state != nullptr &&
                         entries[index].name == name &&
                         std::string_view(state) == expected[index];
    g_free(name);
    g_free(state);
    if (!check(correct, "configuration name or state differs")) return false;
  }
  // Retaining the model also preserves scrolling during status publications.
  auto iter = GtkTreeIter{};
  gtk_tree_model_get_iter_first(model, &iter);
  auto *path = gtk_tree_model_get_path(model, &iter);
  auto *reference = gtk_tree_row_reference_new(model, path);
  gtk_tree_path_free(path);
  pipetune_gtk::renderPresetConfiguration(ui, entries);
  const auto retained = gtk_tree_row_reference_valid(reference) != FALSE;
  gtk_tree_row_reference_free(reference);
  if (!check(retained, "unchanged telemetry must preserve configuration rows")) {
    return false;
  }
  const auto diagnosed = std::vector<pipetune::PresetEntry>{
      {"IR Reverb", State::enabled, {"No impulse response is assigned"}}};
  pipetune_gtk::renderPresetConfiguration(ui, diagnosed);
  gtk_tree_model_get_iter_first(model, &iter);
  auto *diagnosticState = static_cast<gchar *>(nullptr);
  gtk_tree_model_get(model, &iter, 1, &diagnosticState, -1);
  const auto visibleDiagnostic = diagnosticState != nullptr &&
      std::string(diagnosticState).starts_with(expected[0]) &&
      std::string(diagnosticState).find("No impulse response is assigned") != std::string::npos;
  g_free(diagnosticState);
  if (!check(visibleDiagnostic, "an active DSP must display its preparation diagnostic without becoming ignored"))
    return false;
  pipetune_gtk::renderPresetConfiguration(ui, std::vector<pipetune::PresetEntry>{});
  if (!check(gtk_tree_model_iter_n_children(model, nullptr) == 0,
             "loading an empty preset must remove the previous rows")) {
    return false;
  }
  pipetune_gtk::renderPresetConfiguration(ui, std::nullopt);
  return check(gtk_widget_get_visible(ui.presetConfigurationSection) == FALSE,
               "clearing the configuration must hide the section");
}

int main(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--read-clipboard") {
    if (!gtk_init_check(&argc, &argv)) return 1;
    auto *text = gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
    if (!text) return 1;
    std::cout << text;
    g_free(text);
    return 0;
  }
  if (argc != 2) {
    std::cerr << "locale directory is required\n";
    return 1;
  }
  const auto localeDirectory = std::filesystem::path(argv[1]);
  const auto originalLocalization =
      pipetune_gtk::captureUiLocalizationEnvironment();
  const auto english = pipetune_gtk::applyUiLanguage(
      originalLocalization, pipetune_gtk::UiLanguage::english,
      localeDirectory);
  if (!english.warning.empty()) {
    std::cerr << english.warning << '\n';
    return 1;
  }
  gtk_disable_setlocale();
  if (!gtk_init_check(&argc, &argv)) {
    std::cerr << "GTK display is unavailable\n";
    return 1;
  }
  auto *application = gtk_application_new(
      "net.kekyo.pipetune_gtk.tests", G_APPLICATION_NON_UNIQUE);
  auto *registrationError = static_cast<GError *>(nullptr);
  if (!g_application_register(G_APPLICATION(application), nullptr,
                              &registrationError)) {
    std::cerr << "GTK application registration failed: "
              << (registrationError == nullptr
                      ? "unknown error"
                      : registrationError->message)
              << '\n';
    g_clear_error(&registrationError);
    g_object_unref(application);
    return 1;
  }
  auto ui = pipetune_gtk::createMainWindowUi(
      application, "1.2.3", "4.5.6");

  auto width = int{0};
  auto height = int{0};
  gtk_window_get_default_size(GTK_WINDOW(ui.window), &width, &height);
  auto minimumWidth = int{0};
  auto minimumHeight = int{0};
  gtk_widget_get_size_request(ui.window, &minimumWidth, &minimumHeight);
  auto *headerBar = gtk_builder_get_object(ui.builder, "headerBar");
  const auto valid =
      check(ui.builder != nullptr, "main window builder is unavailable") &&
      checkWidgetTypes(ui) && checkSettingsPages(ui) &&
      checkOutputConfigurationDefaultAction(ui) &&
      checkOutputOverview(ui) &&
      checkDspIdleControls(ui) &&
      checkPresetConfiguration(ui, {"Enabled", "Off", "Ignored"}) &&
      checkLanguageChoices(ui) &&
      checkRestoreDefaultsDescription(ui) && checkVersionLinks(ui) &&
      checkLoadMeterHost(ui) &&
      check(gtk_window_get_application(GTK_WINDOW(ui.window)) ==
                application,
            "main window application differs") &&
      check(std::string_view(
                gtk_window_get_title(GTK_WINDOW(ui.window))) ==
                "PipeTune",
            "main window title differs") &&
      check(GTK_IS_HEADER_BAR(headerBar),
            "header bar type differs") &&
      check(std::string_view(gtk_header_bar_get_title(
                GTK_HEADER_BAR(headerBar))) == "PipeTune",
            "header bar title differs") &&
      check(width == 1080 && height == 680,
            "main window default size differs") &&
      check(minimumWidth == 900 && minimumHeight == 560,
            "main window minimum size differs") &&
      check(gtk_stack_switcher_get_stack(
                GTK_STACK_SWITCHER(ui.settingsSwitcher)) ==
                GTK_STACK(ui.settingsStack),
            "settings switcher is not attached to the stack") &&
      check(gtk_box_get_homogeneous(
                GTK_BOX(ui.settingsSwitcher)) == FALSE,
            "settings switcher must fit labels independently") &&
      check(gtk_revealer_get_reveal_child(
                GTK_REVEALER(ui.logRevealer)) == FALSE,
            "log drawer must start collapsed") &&
      check(gtk_widget_get_visible(ui.languageRestartNotice) == FALSE,
            "language restart notice must start hidden") &&
      check(gtk_builder_get_object(ui.builder, "rateApplyButton") == nullptr,
            "per-setting rate Apply button must not exist") &&
      check(gtk_builder_get_object(ui.builder,
                                   "dspBackendApplyButton") == nullptr,
            "per-setting backend Apply button must not exist");

  gtk_widget_hide(ui.window);
  pipetune_gtk::presentMainWindow(ui, 1234);
  const auto suppliedPresentationTime =
      pipetune_gtk::mainWindowPresentationTime(
          ui.window, std::optional<guint32>{1234U});
  const auto generatedPresentationTime =
      pipetune_gtk::mainWindowPresentationTime(ui.window, std::nullopt);
  const auto presentationWorks =
      check(gtk_widget_get_visible(ui.window) != FALSE,
            "presenting the main window must make it visible") &&
      check(g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(ui.settingsStack)), "status") == 0,
            "the window must open on Status") &&
      check(gtk_widget_get_visible(ui.persistentStatusPane) != FALSE,
            "persistent status pane must be visible") &&
      check(gtk_widget_get_visible(ui.settingsPane) != FALSE,
            "settings pane must be visible") &&
      check(gtk_widget_get_visible(ui.logRevealer) == FALSE,
            "collapsed log drawer must not retain window height") &&
      check(suppliedPresentationTime ==
                std::optional<guint32>{1234U},
            "an interaction timestamp must be preserved") &&
      check(generatedPresentationTime.has_value() &&
                generatedPresentationTime.value() != GDK_CURRENT_TIME,
            "an untimed X11 activation must receive a fresh server time");

  gtk_stack_set_transition_duration(GTK_STACK(ui.settingsStack), 0);
  gtk_stack_set_visible_child_name(GTK_STACK(ui.settingsStack),
                                   "advanced");
  pipetune_gtk::presentMainWindow(ui, std::nullopt);
  if (!check(g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(ui.settingsStack)), "advanced") == 0,
             "raising an open window must preserve the active page")) return 1;
  gtk_paned_set_position(GTK_PANED(ui.mainPaned), 455);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ui.logToggleButton),
                               TRUE);
  gtk_revealer_set_transition_duration(GTK_REVEALER(ui.logRevealer), 0);
  gtk_combo_box_set_active(GTK_COMBO_BOX(ui.logFilterCombo), 2);
  pipetune_gtk::setLogDrawerVisible(ui, true);
  const auto viewState =
      pipetune_gtk::captureMainWindowViewState(ui);
  pipetune_gtk::destroyMainWindowUi(ui);
  while (gtk_events_pending() != FALSE) {
    gtk_main_iteration();
  }
  ui = pipetune_gtk::createMainWindowUi(
      application, "1.2.3", "4.5.6");
  gtk_stack_set_transition_duration(GTK_STACK(ui.settingsStack), 0);
  gtk_revealer_set_transition_duration(GTK_REVEALER(ui.logRevealer), 0);
  pipetune_gtk::restoreMainWindowViewState(ui, viewState);
  const auto *restoredPage = gtk_stack_get_visible_child_name(
      GTK_STACK(ui.settingsStack));
  const auto rebuildPreservesView =
      check(restoredPage != nullptr &&
                std::string_view(restoredPage) == "advanced",
            "a presentation rebuild must retain the selected page") &&
      check(gtk_paned_get_position(GTK_PANED(ui.mainPaned)) == 455,
            "a presentation rebuild must retain the pane position") &&
      check(gtk_toggle_button_get_active(
                GTK_TOGGLE_BUTTON(ui.logToggleButton)) != FALSE &&
                gtk_widget_get_visible(ui.logRevealer) != FALSE,
            "a presentation rebuild must retain log visibility") &&
      check(gtk_combo_box_get_active(
                GTK_COMBO_BOX(ui.logFilterCombo)) == 2,
            "a presentation rebuild must retain the log filter");
  pipetune_gtk::destroyMainWindowUi(ui);

  const auto japanese = pipetune_gtk::applyUiLanguage(
      originalLocalization, pipetune_gtk::UiLanguage::japanese,
      localeDirectory);
  auto japaneseUi = pipetune_gtk::createMainWindowUi(
      application, "1.2.3", "4.5.6");
  const auto japanesePresentationWorks =
      check(japanese.warning.empty(),
            "Japanese localization could not be applied") &&
      check(std::string_view(gtk_button_get_label(
                GTK_BUTTON(japaneseUi.restoreDefaultsButton))) ==
                "既定値に戻す",
            "GtkBuilder button was not translated") &&
      check(std::string_view(
                pipetune_gtk::translate("Connected")) == "接続済み",
            "dynamic presentation text was not translated") &&
      checkJapaneseMeasuredStatusLabels() &&
      checkPresetConfiguration(japaneseUi, {"有効", "オフ", "無視"});
  pipetune_gtk::destroyMainWindowUi(japaneseUi);
  pipetune_gtk::restoreUiLocalizationEnvironment(
      originalLocalization);
  g_object_unref(application);
  return valid && presentationWorks && rebuildPreservesView &&
                 japanesePresentationWorks
             ? 0
             : 1;
}
