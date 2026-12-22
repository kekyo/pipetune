/* pipetune - Engine and User Interface for Applied EffeTune DSP on a Linux Desktop
 * Copyright (c) Kouji Matsui. (@kekyo@mi.kekyo.net)
 * Under MIT.
 * https://github.com/kekyo/pipetune/
 */
#include "output-level-meter.h"
#include "localization.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

namespace pipetune_gtk {

OutputLevelMeterWidgets createOutputLevelMeter(std::size_t channel) {
  const auto number = std::to_string(channel);
  auto *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  auto *bar = gtk_level_bar_new();
  auto *value = gtk_label_new("");
  auto *label = gtk_label_new(("Ch " + number).c_str());
  gtk_orientable_set_orientation(GTK_ORIENTABLE(bar), GTK_ORIENTATION_VERTICAL);
  gtk_level_bar_set_inverted(GTK_LEVEL_BAR(bar), TRUE);
  gtk_level_bar_set_max_value(GTK_LEVEL_BAR(bar), 60);
  gtk_widget_set_halign(bar, GTK_ALIGN_CENTER);
  gtk_widget_set_no_show_all(value, TRUE);
  gtk_widget_set_no_show_all(label, TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(label), "output-channel");
  gtk_style_context_add_class(gtk_widget_get_style_context(bar), "output-level-meter");
  gtk_box_pack_start(GTK_BOX(root), value, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(root), bar, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(root), label, FALSE, FALSE, 0);
  return {root, bar, value, label, number};
}

void layoutOutputLevelMeter(const OutputLevelMeterWidgets &widgets,
                            int width, int height) {
  // Leave a gap between neighboring bars even at the maximum channel count.
  gtk_widget_set_size_request(widgets.levelBar, std::clamp(width / 2, 2, 32), -1);
  gtk_widget_set_visible(widgets.valueLabel, width >= 48 && height >= 72);
  gtk_widget_set_visible(widgets.channelLabel, width >= 16 && height >= 28);
  const auto label = width < 40 ? widgets.number : "Ch " + widgets.number;
  if (label != gtk_label_get_text(GTK_LABEL(widgets.channelLabel))) {
    gtk_label_set_text(GTK_LABEL(widgets.channelLabel), label.c_str());
  }
}

void updateOutputLevelMeter(const OutputLevelMeterWidgets &widgets,
    std::string_view purpose,
    std::optional<float> peak) {
  const auto available = peak && std::isfinite(*peak) && *peak >= 0;
  const auto db = available && *peak > 0
      ? 20 * std::log10(static_cast<double>(*peak)) : -INFINITY;
  auto text = std::string(available ? "−∞" : "—");
  if (available && *peak > 0) {
    auto buffer = std::array<char, 32>{};
    std::snprintf(buffer.data(), buffer.size(), db > 0 ? "+%.1f" : "%.1f", db);
    text = buffer.data();
  }
  gtk_level_bar_set_value(GTK_LEVEL_BAR(widgets.levelBar), std::clamp(db + 60, 0.0, 60.0));
  gtk_label_set_text(GTK_LABEL(widgets.valueLabel), text.c_str());
  auto *style = gtk_widget_get_style_context(widgets.levelBar);
  for (const auto *name : {"output-level-high", "output-level-overload"})
    gtk_style_context_remove_class(style, name);
  if (db >= 0) gtk_style_context_add_class(style, "output-level-overload");
  else if (db >= -6) gtk_style_context_add_class(style, "output-level-high");
  const auto name = "Ch " + widgets.number + (purpose.empty() ? "" : " · " + std::string(purpose));
  const auto valueDescription = available ? text + " dBFS" : std::string(translate("Unavailable"));
  const auto accessibleName = name + ": " + valueDescription;
  const auto *description = translate("Peak output level before device volume. Silence is −∞ dBFS; 0 dBFS is full scale.");
  atk_object_set_name(gtk_widget_get_accessible(widgets.levelBar), accessibleName.c_str());
  atk_object_set_description(gtk_widget_get_accessible(widgets.levelBar), description);
  const auto tooltip = accessibleName + "\n" + description;
  gtk_widget_set_tooltip_text(widgets.root, tooltip.c_str());
}

} // namespace pipetune_gtk
