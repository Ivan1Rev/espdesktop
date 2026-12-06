#pragma once

#include "sheets_api.h"
#include "app_sheet_cards.h"
#include "now_playing_state.h"
#include "widget_card.h"

// Mac Companion controls.
// The same visual, binding, interaction, layout, and cleanup entry points serve
// main-grid and subpage cards while preserving their established ownership.
// Contract coverage markers: type == "", "alarm_action",
// "companion", "fan_switch", "light_switch", "push".

namespace espdesktop::cards {

struct ObsConfirmationFonts {
  const lv_font_t *message = nullptr;
  const lv_font_t *icon = nullptr;
};

inline ObsConfirmationFonts &obs_confirmation_fonts() {
  static ObsConfirmationFonts fonts;
  return fonts;
}

// Fork add-on (spec D1): the `widget` card type has its own runtime driver;
// every entry point below hands it over before the stock dispatch.
inline bool widget_card_driver(const Context &context) {
  return context.runtime.driver == card_runtime::CardDriverId::WIDGET;
}

inline const widgets::KindInfo &widget_card_kind(const ParsedCfg &config) {
  return widgets::kind_info(widgets::option_raw(config.options, "widget_kind"));
}

// A kind with its own drawing hides the card's icon and label; the others are
// an ordinary icon + label card (a kind that is not built yet: its icon and
// name, and it takes no taps). The timer kind then keeps its label up to date.
inline void widget_card_setup_visual(BtnSlot &slot, const ParsedCfg &config) {
  const widgets::KindInfo &info = widget_card_kind(config);
  if (slot.sensor_container) lv_obj_add_flag(slot.sensor_container, LV_OBJ_FLAG_HIDDEN);
  if (widgets::draws_own_content(info.kind)) {
    if (slot.icon_lbl) lv_obj_add_flag(slot.icon_lbl, LV_OBJ_FLAG_HIDDEN);
    if (slot.text_lbl) lv_obj_add_flag(slot.text_lbl, LV_OBJ_FLAG_HIDDEN);
    widgets::build(slot.btn, info.kind, config.options);
    // Clocks and the date open the calendar sheet; without one (before phase
    // P7) the card takes no taps, so it does not flash for nothing.
    if (widgets::opens_calendar(info.kind) && !espdesktop::sheets::is_registered("calendar"))
      lv_obj_clear_flag(slot.btn, LV_OBJ_FLAG_CLICKABLE);
    // The weather widget opens the weather sheet (phase P3); a build without
    // it shows the weather and takes no taps.
    if (widgets::opens_weather(info.kind) && !espdesktop::sheets::is_registered("weather"))
      lv_obj_clear_flag(slot.btn, LV_OBJ_FLAG_CLICKABLE);
    // The performance widget opens the "This PC" sheet (phase P7).
    if (widgets::opens_performance(info.kind) && !espdesktop::sheets::is_registered("performance"))
      lv_obj_clear_flag(slot.btn, LV_OBJ_FLAG_CLICKABLE);
    return;
  }
  if (slot.icon_lbl) lv_label_set_display_text(slot.icon_lbl, find_icon(info.icon_name));
  if (slot.text_lbl) lv_label_set_display_text(slot.text_lbl, config.label.empty() ? info.label : config.label.c_str());
  if (!info.built) {
    lv_obj_clear_flag(slot.btn, LV_OBJ_FLAG_CLICKABLE);
    return;
  }
  // The settings widget (phase P8) opens the settings sheet; a build without
  // it shows the gear and takes no taps.
  if (info.kind == widgets::Kind::SETTINGS && !espdesktop::sheets::is_registered("settings")) {
    lv_obj_clear_flag(slot.btn, LV_OBJ_FLAG_CLICKABLE);
    return;
  }
  // The layouts widget (phase P9) the same with the layouts sheet.
  if (info.kind == widgets::Kind::LAYOUTS && !espdesktop::sheets::is_registered("layouts")) {
    lv_obj_clear_flag(slot.btn, LV_OBJ_FLAG_CLICKABLE);
    return;
  }
  widgets::build(slot.btn, info.kind, config.options, slot.text_lbl);
}

inline bool basic_action_driver_matches(const Context &context,
                                        const ParsedCfg &) {
  using Driver = card_runtime::CardDriverId;
  switch (context.runtime.driver) {
    case Driver::COMPANION:
      return true;
    default:
      return false;
  }
}

inline bool basic_action_driver_setup_visual(
    BtnSlot &slot, const ParsedCfg &config, const Context &context,
    uint32_t sensor_color = theme_display_color(current_theme().surface_secondary)) {
  using Driver = card_runtime::CardDriverId;
  if (widget_card_driver(context)) {
    widget_card_setup_visual(slot, config);
    return true;
  }
  if (!basic_action_driver_matches(context, config)) return false;
  switch (context.runtime.driver) {
    case Driver::COMPANION:
      setup_companion_card(slot, config, sensor_color);
      break;
    default:
      setup_toggle_visual(slot, config);
      break;
  }
  return true;
}

inline bool basic_action_driver_attach_interaction(
    BtnSlot &slot, const ParsedCfg &config, const Context &context) {
  if (widget_card_driver(context)) return true;
  if (context.runtime.driver == card_runtime::CardDriverId::COMPANION &&
      (companion_metric_key_valid(config.entity) || companion_obs_status_card(config.entity))) {
    lv_obj_clear_flag(slot.btn, LV_OBJ_FLAG_CLICKABLE);
  }
  return basic_action_driver_matches(context, config);
}

inline void setup_apple_shortcut_detail(lv_obj_t *button, const lv_font_t *font) {
  for (auto &ref : companion_card_refs()) {
    if (ref.button != button || !ref.text_label) continue;
    if (!ref.shortcut_detail) {
      ref.shortcut_detail = companion_create_card_detail(button);
      ref.shortcut_binding = companion_next_request_number();
      lv_obj_set_user_data(ref.shortcut_detail, ref.text_label);
      lv_obj_add_flag(ref.shortcut_detail, LV_OBJ_FLAG_HIDDEN);
    }
    if (font) lv_obj_set_style_text_font(ref.shortcut_detail, font, LV_PART_MAIN);
    if (!lv_obj_has_flag(ref.shortcut_detail, LV_OBJ_FLAG_HIDDEN))
      companion_layout_card_detail(ref.text_label, ref.shortcut_detail);
    return;
  }
}

inline bool basic_action_driver_refresh_layout(
    BtnSlot &slot, const ParsedCfg &config, const Context &context,
    const DisplayProfile &display, int row_span, int col_span) {
  if (widget_card_driver(context)) {
    widgets::LayoutFonts fonts;
    fonts.title = slot.btn ? lv_obj_get_style_text_font(slot.btn, LV_PART_MAIN) : nullptr;
    fonts.small = display_small_text_font(display, fonts.title);
    fonts.icon = display.fonts.icon;
    widgets::layout(slot.btn, fonts, row_span, col_span);
    return true;
  }
  if (!basic_action_driver_matches(context, config)) return false;
  if (companion_metric_key_valid(config.entity)) {
    if (large_number_square_card_layout(row_span, col_span) &&
        card_large_numbers_active_for_layout(config, row_span, col_span) &&
        display_large_sensor_font(display)) {
      apply_large_sensor_number_style(
        slot, display_large_sensor_font(display),
        display_large_sensor_unit_offset_percent(display));
    } else if (slot.sensor_lbl && display_sensor_font(display)) {
      lv_obj_set_style_text_font(slot.sensor_lbl, display_sensor_font(display), LV_PART_MAIN);
    }
  }
  const bool status = companion_obs_status_card(config.entity);
  const bool output = companion_obs_output_card(config.entity);
  const bool scene = companion_obs_scene_card(config.entity);
  const bool default_scene_icon = scene && (config.icon.empty() || config.icon == "Auto" ||
    config.icon == "Image" || config.icon == "Image Card Loading");
  const bool mic = companion_obs_audio_uuid(config.entity, "obs.mute.");
  if (status || scene || mic || config.entity == "obs.take" || config.entity == "obs.brb" ||
      config.entity == "obs.replay" || output || config.entity == "obs.studio" ||
      config.entity == "obs.transition" || companion_obs_transition_target(config.entity) || config.entity == "obs.replay.buffer")
    companion_setup_obs_detail(slot.btn, display_small_text_font(display),
      status || default_scene_icon || (output && companion_obs_output_auto_icon(config.entity, config.icon))
        ? slot.icon_lbl : nullptr);
  if (companion_obs_confirmation_supported(config.entity))
    obs_confirmation_fonts() = {display_switch_confirmation_message_font(display), display.fonts.icon};
  if (companion_apple_shortcut_action(config.entity))
    setup_apple_shortcut_detail(slot.btn, display_small_text_font(display));
  return true;
}

inline bool basic_action_driver_cleanup(
    BtnSlot &, const ParsedCfg &config, const Context &context) {
  if (widget_card_driver(context)) return true;
  // Main-grid allocations are released by grid_phase2; subpage allocations
  // are tied to their LVGL owner. Local registries reset before each rebuild.
  return basic_action_driver_matches(context, config);
}

template<typename T>
inline T *basic_action_driver_track(const Context &context,
                                    lv_obj_t *owner, T *ptr) {
  return context.surface == Surface::SUBPAGE
    ? grid_delete_with_owner(owner, ptr)
    : grid_track_runtime_allocation(owner, ptr);
}

struct ToggleDriverState {
  bool *has_sensor = nullptr;
  bool *sensor_text_mode = nullptr;
  bool *has_icon_on = nullptr;
  const char **icon_off = nullptr;
  const char **icon_on = nullptr;
};

inline bool basic_action_driver_bind_main(
    BtnSlot &slot, const ParsedCfg &config, const Context &context,
    const GridConfig &, const CardPalette &,
    const DisplayProfile &, lv_obj_t *, int,
    ToggleDriverState) {
  using Driver = card_runtime::CardDriverId;
  if (widget_card_driver(context)) return true;  // no subscriptions: widgets::loop follows its data
  if (!basic_action_driver_matches(context, config)) return false;
  switch (context.runtime.driver) {
    default:
      break;
  }
  return true;
}

struct BasicActionSubpageEnvironment {
  const GridConfig *grid_config = nullptr;
  const ParsedCfg *parent_config = nullptr;
  CardPalette palette;
  DisplayProfile display;
  lv_obj_t *grid_page = nullptr;
  int grid_cols = 1;
  std::function<void(const std::string &)> add_parent_indicator;
  bool parent_indicator_enabled = false;
  int *child_allocation_index = nullptr;
  int child_capacity = 0;
  bool *child_was_on = nullptr;
  lv_obj_t *parent_btn = nullptr;
  lv_obj_t *parent_icon = nullptr;
  int parent_index = 0;
  bool parent_has_icon_on = false;
  const char *parent_icon_off = nullptr;
  const char *parent_icon_on = nullptr;
  int *parent_on_count = nullptr;
};

inline void show_apple_shortcut_completion(lv_obj_t *button, uint32_t binding) {
  for (const auto &ref : companion_card_refs()) {
    // A rebuilt dashboard can reuse the same button for a different card.
    if (ref.button != button || ref.shortcut_binding != binding || !ref.shortcut_detail) continue;
    auto *detail = ref.shortcut_detail;
    lv_label_set_display_text(detail, espdesktop_i18n_key("done"));
    lv_obj_clear_flag(detail, LV_OBJ_FLAG_HIDDEN);
    companion_layout_card_detail(ref.text_label, detail);
    sync_bound_card_text_color(button);

    // LVGL deletes animations owned by the detail label when a card is rebuilt.
    lv_anim_delete(detail, nullptr);
    lv_anim_t expiry;
    lv_anim_init(&expiry);
    lv_anim_set_var(&expiry, detail);
    lv_anim_set_duration(&expiry, 5000);
    lv_anim_set_completed_cb(&expiry, [](lv_anim_t *animation) {
      auto *detail = static_cast<lv_obj_t *>(animation->var);
      auto *title = static_cast<lv_obj_t *>(lv_obj_get_user_data(detail));
      lv_obj_add_flag(detail, LV_OBJ_FLAG_HIDDEN);
      lv_obj_align(title, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    });
    lv_anim_start(&expiry);
    return;
  }
}

inline void run_apple_shortcut_card(lv_obj_t *button, const std::string &action_id,
                                    const std::string &request_id) {
  for (const auto &ref : companion_card_refs()) {
    if (ref.button != button || !ref.shortcut_detail) continue;
    companion_expect_action_result(request_id, [button, binding = ref.shortcut_binding]() {
      show_apple_shortcut_completion(button, binding);
    }, 0, CompanionActionSuccess::PERFORMED);
    break;
  }
  if (!invoke_companion_action(action_id, request_id)) {
    companion_cancel_action_result(request_id);
    ESP_LOGW("companion", "Action unavailable: %s", action_id.c_str());
    return;
  }
  if (!button) return;

  // Touch-down has already consumed the release. Show the pressed colour
  // briefly, and let LVGL cancel the animation if the card is deleted.
  lv_obj_add_state(button, APPLE_SHORTCUT_TAP_STATE);
  sync_bound_card_text_color(button);
  lv_anim_t pulse;
  lv_anim_init(&pulse);
  lv_anim_set_var(&pulse, button);
  lv_anim_set_values(&pulse, 0, 1);
  lv_anim_set_duration(&pulse, 160);
  lv_anim_set_exec_cb(&pulse, [](void *object, int32_t finished) {
    if (!finished) return;
    auto *card = static_cast<lv_obj_t *>(object);
    lv_obj_clear_state(card, APPLE_SHORTCUT_TAP_STATE);
    sync_bound_card_text_color(card);
  });
  lv_anim_start(&pulse);
}

struct CompanionSubpageActionContext {
  ParsedCfg card;
  std::string subpage_application;
};

inline bool invoke_confirmable_obs_action(const ParsedCfg &card, lv_obj_t *button,
                                          const std::string &request_id) {
  if (!button || screen_lock_enabled()) return false;
  const auto shown = companion_rendered_obs_action(button);
  if (shown.id.empty() || !companion_action_available(shown.id)) return false;
  const auto mode = cfg_option_value(card.options, "obs_confirm");
  if (!companion_obs_needs_confirmation(card.entity, mode, shown.label, shown.obs_state))
    return invoke_companion_action(shown.id, request_id);

  using Kind = ControlModalKind;
  const auto &fonts = obs_confirmation_fonts();
  auto shell = control_modal_open_shell(Kind::OBS_OUTPUT_CONFIRMATION, button, 100, fonts.icon, [] {
    control_modal_delete_overlay(Kind::OBS_OUTPUT_CONFIRMATION, control_modal_active().overlay);
  });
  if (!shell.panel) return false;
  const auto &layout = shell.layout;
  const auto *font = lv_obj_get_style_text_font(button, LV_PART_MAIN);
  auto message = cfg_option_value(card.options, "confirm_message");
  if (message.empty()) {
    const bool turning_off = shown.obs_state == OBSCardState::unknown ? shown.label == "On" : shown.obs_state == OBSCardState::toggle_on;
    if (card.entity == "obs.studio") {
      message = espdesktop_i18n_key(turning_off ? "turn_off_studio_mode" : "turn_on_studio_mode");
    } else if (card.entity == "obs.replay.buffer") {
      message = espdesktop_i18n_key(turning_off ? "stop_replay_buffer_prompt" : "start_replay_buffer_prompt");
    } else if (card.entity == "obs.output.virtualcam") {
      const bool running = shown.obs_state == OBSCardState::unknown ? shown.label.rfind("Stop ", 0) == 0
        : obs_card_presentation(shown.obs_state).lit;
      message = espdesktop_i18n_key(running ? "stop_virtual_camera_prompt" : "start_virtual_camera_prompt");
    } else {
      message = shown.label + "?";
    }
  }
  auto *prompt = control_modal_create_title(shell.panel, message,
      shell.content_w, fonts.message ? fonts.message : font, 100);
  lv_label_set_long_mode(prompt, LV_LABEL_LONG_WRAP);

  const auto scaled = [&](lv_coord_t value, lv_coord_t minimum) {
    return std::max(minimum, control_modal_scaled_px(value, layout.short_side));
  };
  const lv_coord_t gap = scaled(12, 8);
  const lv_coord_t message_gap = scaled(28, 18);
  const lv_coord_t height = scaled(52, 36);
  const lv_coord_t max_width = (shell.content_w - gap) / 2;
  const lv_coord_t min_width = std::min(max_width, std::max<lv_coord_t>(56, height + scaled(16, 0)));
  const uint32_t accent = current_button_primary_color();
  auto *cancel = control_modal_create_text_button(shell.panel, switch_confirmation_no_text(card),
      max_width, min_width, height, height / 2, theme_display_color(current_theme().border), font);
  auto *confirm = control_modal_create_text_button(shell.panel, switch_confirmation_yes_text(card),
      max_width, min_width, height, height / 2, accent, font);
  lv_obj_set_style_text_color(lv_obj_get_child(confirm, 0), lv_color_hex(readable_text_color_for_bg(accent)), LV_PART_MAIN);
  lv_obj_update_layout(shell.panel);
  const lv_coord_t prompt_height = lv_obj_get_height(prompt);
  const lv_coord_t actions_height = std::max(lv_obj_get_height(cancel), lv_obj_get_height(confirm));
  const lv_coord_t group_height = prompt_height + message_gap + actions_height;
  const lv_coord_t top_limit = layout.inset + layout.back_size + message_gap;
  const lv_coord_t bottom_limit = layout.panel_h - layout.inset - group_height;
  auto group_top = std::max<lv_coord_t>(top_limit, (layout.panel_h - group_height) / 2);
  group_top = std::max(layout.inset, std::min(group_top, bottom_limit));
  const lv_coord_t actions_y = group_top + prompt_height + message_gap + actions_height / 2 - layout.panel_h / 2;
  lv_obj_align(prompt, LV_ALIGN_CENTER, 0, group_top + prompt_height / 2 - layout.panel_h / 2);
  lv_obj_align(cancel, LV_ALIGN_CENTER, -(lv_obj_get_width(confirm) + gap) / 2, actions_y);
  lv_obj_align(confirm, LV_ALIGN_CENTER, (lv_obj_get_width(cancel) + gap) / 2, actions_y);
  lv_obj_add_event_cb(cancel, [](lv_event_t *) {
    control_modal_force_close_active();
  }, LV_EVENT_CLICKED, nullptr);

  struct Confirmation {
    std::string action;
    lv_obj_t *screen;
    uint32_t armed_at;
  };
  auto *checked = grid_delete_with_owner(confirm,
      new Confirmation{shown.id, lv_obj_get_screen(button), esphome::millis()});
  lv_obj_add_event_cb(confirm, [](lv_event_t *event) {
    auto *checked = static_cast<Confirmation *>(lv_event_get_user_data(event));
    if (checked && !screen_lock_enabled() && checked->screen == lv_scr_act() &&
        esphome::millis() - checked->armed_at <= 15000) {
      const auto request = "obs-" + std::to_string(companion_next_request_number());
      invoke_companion_action(checked->action, request);
    }
    control_modal_force_close_active();
  }, LV_EVENT_CLICKED, checked);
  return true;
}

// Add-on (app pop-ups, option app_sheet): the sheet a tap on this app card
// opens on the panel besides sending the app's action to the computer. Empty
// for the stock behaviour: the option is off, or this firmware has no sheet
// for its value. The sheets are registered under the option's own values
// ("now_playing", "claude_usage", "trading"); "default" is the default app
// sheet ("app"), which open_card_tap_sheet() fills from the card.
inline std::string companion_card_tap_sheet(const ParsedCfg &card) {
  const std::string sheet = companion_app_sheet(card);
  if (sheet.empty()) return {};
  if (sheet == "default") return espdesktop::sheets::app_sheet_available() ? sheet : std::string{};
  return espdesktop::sheets::is_registered(sheet.c_str()) ? sheet : std::string{};
}

// Owner's note 10 (2026-12-04): when the app is already running on the
// computer, a tap on its card only opens its controls on the panel; it does
// not open or raise the app again. Known only for the Spotify player: the
// now-playing state is available exactly while Spotify runs and its bridge
// to the companion is connected (it turns unavailable when Spotify quits or
// the companion is away for more than the reconnect grace).
inline bool companion_card_tap_only_opens_sheet(const std::string &tap_sheet) {
  if (tap_sheet != "now_playing") return false;
  return espdesktop::now_playing::playback_available(espdesktop::now_playing::store().snapshot());
}

// A tap on a widget card. now_playing: the player sheet, and the app named by
// widget_app on the computer with the Spotify card's rule (owner's note 10):
// only when Spotify is not running already. tools: the tools sheet. timer:
// the timer sheet. clock, clock_analog, date: the calendar sheet if there is
// one. weather: the weather sheet. settings: the settings sheet (phase P8).
// layouts: the saved layouts sheet (phase P9).
// performance: the "This PC" sheet (phase P7).
// A kind that is not built does nothing. Returns false when the tap did nothing.
inline bool widget_card_tap(const ParsedCfg &config, const std::string &request_id) {
  const widgets::KindInfo &info = widget_card_kind(config);
  switch (info.kind) {
    case widgets::Kind::NOW_PLAYING: {
      const std::string app = cfg_option_value(config.options, "widget_app");
      if (!app.empty() && !companion_card_tap_only_opens_sheet("now_playing") &&
          !invoke_companion_action(app, request_id, "")) {
        companion_cancel_action_result(request_id);
        ESP_LOGW("widget", "App action unavailable: %s", app.c_str());
      }
      return espdesktop::sheets::open_by_name("now_playing");
    }
    case widgets::Kind::TOOLS:
      return espdesktop::sheets::open_by_name("tools");
    case widgets::Kind::TIMER:
      return espdesktop::sheets::open_by_name("timer");
    case widgets::Kind::WEATHER:
      return espdesktop::sheets::open_by_name("weather");
    case widgets::Kind::SETTINGS:
      return espdesktop::sheets::open_by_name("settings");
    case widgets::Kind::LAYOUTS:
      return espdesktop::sheets::open_by_name("layouts");
    case widgets::Kind::PERFORMANCE:
      return espdesktop::sheets::open_by_name("performance");
    case widgets::Kind::CLOCK:
    case widgets::Kind::CLOCK_ANALOG:
    case widgets::Kind::DATE:
      // Looked up by name: does nothing while no calendar sheet is registered.
      return espdesktop::sheets::open_by_name("calendar");
    default:
      return false;
  }
}

inline bool invoke_saved_companion_card(const ParsedCfg &card, const std::string &request_id,
                                         const std::string &subpage_application = {},
                                         lv_obj_t *button = nullptr) {
  if (companion_obs_confirmation_supported(card.entity))
    return invoke_confirmable_obs_action(card, button, request_id);
  if (companion_obs_tokenized_card(card.entity))
    return invoke_companion_action(companion_rendered_obs_action(button).id, request_id);
  if (companion_obs_status_card(card.entity)) return false;
  return companion_encoded_url(card.sensor).empty()
    ? invoke_companion_action_for_app(card.entity, request_id, subpage_application,
                                     companion_folder_open_behavior(card),
                                     cfg_option_value(card.options, "app_shortcut_preset"),
                                     esphome::millis())
    : invoke_companion_url(card.sensor, request_id, companion_url_opens_new_window(card));
}

// The page key of the shortcut page this card owns (its folder page), 0 when
// it has none. Home-page cards own the page keyed by their slot; cards on
// folder pages and extra home pages are found through the navigation table.
inline int companion_app_shortcut_page_key(const ParsedCfg &card, lv_obj_t *button, int root_slot) {
  if (!companion_app_shortcuts_enabled(card)) return 0;
  if (button)
    for (const auto &entry : navigation_subpages())
      if (entry.owner_button == button) return entry.slot;
  if (root_slot > 0 && espdesktop::grid_native_page(root_slot)) return root_slot;
  return 0;
}

inline std::string companion_card_glyph(const std::string &icon, const char *fallback_name) {
  if (icon.empty() || icon == "Auto") return find_icon(fallback_name);
  return find_icon(icon.c_str());
}

// The default app sheet (phase P6, mock-up 16) for this app card: its
// picture (when the card shows the app's own icon), name, the first four
// cards of its shortcut page, and how to send their actions. action_sent:
// this tap sent the app's action (the sheet says "Opened on your computer").
inline bool open_default_app_sheet(const ParsedCfg &card, int shortcut_page_key, bool action_sent) {
  using espdesktop::sheets::APP_TILE_CLOSE;
  using espdesktop::sheets::APP_TILE_FRONT;
  espdesktop::sheets::AppSheetRequest request;
  request.app_id = card.entity;
  request.name = !card.label.empty() ? card.label : companion_default_action_label(card.entity);
  request.glyph = companion_card_glyph(card.icon, "Application");
  request.action_sent = action_sent;
#ifdef ESP_PLATFORM
  // The picture: the app's own icon, as the card shows it, scaled to 92 px
  // once (the 240 px copy is only borrowed for that). Without one, the
  // card's icon glyph.
  constexpr int SIDE = 92;
  std::array<uint8_t, 32> icon_hash{};
  if (esphome::companion::app_icon_store().hash_for(card.entity, &icon_hash)) {
    auto *full = static_cast<uint8_t *>(
        heap_caps_malloc(esphome::companion::APP_ICON_PIXEL_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (full && esphome::companion::app_icon_store().copy_pixels(card.entity, full,
                                                                 esphome::companion::APP_ICON_PIXEL_BYTES)) {
      auto *small = static_cast<uint8_t *>(heap_caps_malloc(SIDE * SIDE * 3, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
      if (small) {
        espdesktop::app_icon::resize_pixels(full, esphome::companion::APP_ICON_SIDE, small, SIDE);
        request.icon = small;
        request.icon_side = SIDE;
        request.have_average = espdesktop::app_sheet::average_colour(small, SIDE, request.average_rgb);
      }
    }
    heap_caps_free(full);
  }
#endif
  // The owner's shortcuts for this app: the first four action cards of its
  // shortcut page, in the order they show there.
  std::vector<ParsedCfg> shortcuts;
  std::string order;
  std::vector<SubpageBtn> buttons;
  if (shortcut_page_key > 0 && grid_read_native_subpage(shortcut_page_key, order, buttons)) {
    for (size_t index : espdesktop::app_sheet::ordered_cards(order, buttons.size())) {
      if (shortcuts.size() == 4) break;
      ParsedCfg shortcut = parsed_cfg_from_subpage_btn(buttons[index]);
      if (shortcut.type != "companion" || shortcut.entity.empty() || companion_metric_key_valid(shortcut.entity) ||
          companion_obs_status_card(shortcut.entity) || companion_apple_shortcut_action(shortcut.entity))
        continue;
      request.shortcuts.push_back({!shortcut.label.empty() ? shortcut.label
                                                            : companion_default_action_label(shortcut.entity),
                                   companion_card_glyph(shortcut.icon, "Shortcut Command")});
      shortcuts.push_back(std::move(shortcut));
    }
  }
  request.invoke = [app = card, shortcuts = std::move(shortcuts)](int tile) -> bool {
    char request_id[24];
    snprintf(request_id, sizeof(request_id), "as-%08lx", static_cast<unsigned long>(companion_next_request_number()));
    if (tile == APP_TILE_CLOSE) {
      auto &runtime = companion_runtime_service();
      if (!runtime.window_close_supported() || !runtime.action_sender || !companion_action_available(app.entity))
        return false;
      return runtime.action_sender(std::string(COMPANION_WINDOW_CLOSE_ACTION_PREFIX) + app.entity, request_id,
                                   "new_window", "");
    }
    const ParsedCfg *target = nullptr;
    std::string subpage_application;
    if (tile == APP_TILE_FRONT) {
      target = &app;
    } else if (tile >= 0 && static_cast<size_t>(tile) < shortcuts.size()) {
      target = &shortcuts[tile];
      // Exactly as on the shortcut page: app-scoped keys go to this app.
      if (target->entity.rfind("shortcut.", 0) == 0) subpage_application = app.entity;
    }
    if (!target) return false;
    const bool sent = invoke_saved_companion_card(*target, request_id, subpage_application);
    if (!sent) {
      companion_cancel_action_result(request_id);
      ESP_LOGW("companion", "Action unavailable: %s", target->entity.c_str());
    }
    return sent;
  };
  request.focused = [id = card.entity]() { return companion_application_focused(id); };
  request.can_close = [id = card.entity]() {
    return companion_runtime_service().window_close_supported() && companion_action_available(id);
  };
  return espdesktop::sheets::open_app_sheet(std::move(request));
}

// Opens what companion_card_tap_sheet() chose for a tap on `card`.
inline bool open_card_tap_sheet(const std::string &tap_sheet, const ParsedCfg &card, lv_obj_t *button,
                                int root_slot, bool action_sent) {
  if (tap_sheet == "default")
    return open_default_app_sheet(card, companion_app_shortcut_page_key(card, button, root_slot), action_sent);
  return espdesktop::sheets::open_by_name(tap_sheet.c_str());
}

// Debug / tests ("app_<slot>" in POST /api/v1/debug/sheet): the default app
// sheet of home slot <slot>, sending nothing.
inline bool open_default_app_sheet_for_slot(int slot) {
  const ParsedCfg card = grid_layout_card_config(slot, {});
  if (!companion_app_launch_card(card)) return false;
  return open_default_app_sheet(card, companion_app_shortcut_page_key(card, nullptr, slot), false);
}

inline bool basic_action_driver_bind_subpage(
    BtnSlot &slot, const ParsedCfg &config, const Context &context,
    const BasicActionSubpageEnvironment &environment) {
  using Driver = card_runtime::CardDriverId;
  if (widget_card_driver(context)) {
    if (!widget_card_kind(config).built) return true;
    auto *click = grid_delete_with_owner(slot.btn, new ParsedCfg(config));
    bind_immediate_button_action(slot.btn, [](lv_event_t *event) {
      auto *card = static_cast<ParsedCfg *>(lv_event_get_user_data(event));
      if (!card) return;
      char request_id[24];
      snprintf(request_id, sizeof(request_id), "wg-%08lx", static_cast<unsigned long>(companion_next_request_number()));
      widget_card_tap(*card, request_id);
    }, click);
    return true;
  }
  if (!basic_action_driver_matches(context, config)) return false;
  switch (context.runtime.driver) {
    case Driver::COMPANION: {
      if (companion_metric_key_valid(config.entity) || companion_obs_status_card(config.entity)) break;
      std::string subpage_application;
      if (config.type == "companion" && environment.parent_config &&
          companion_app_shortcuts_enabled(*environment.parent_config) &&
          config.entity.rfind("shortcut.", 0) == 0)
        subpage_application = environment.parent_config->entity;
      auto *click = grid_delete_with_owner(slot.btn,
        new CompanionSubpageActionContext{config, subpage_application});
      const auto action = [](lv_event_t *event) {
        auto *context = static_cast<CompanionSubpageActionContext *>(lv_event_get_user_data(event));
        if (!context) return;
        const auto *card = &context->card;
        // With a sheet to show, this tap does not open the app's shortcut page.
        const std::string tap_sheet = companion_card_tap_sheet(*card);
        if (companion_card_tap_only_opens_sheet(tap_sheet)) {
          espdesktop::sheets::open_by_name(tap_sheet.c_str());
          return;
        }
        if (tap_sheet.empty() && companion_app_shortcuts_enabled(*card)) {
          auto *button = static_cast<lv_obj_t *>(lv_event_get_target(event));
          const auto started = esphome::millis();
          auto *screen = companion_app_subpage_opens_on_press(card->entity)
              ? navigation_screen_for_button(button) : nullptr;
          if (screen && lv_obj_is_valid(screen)) {
            navigation_begin_page_open(screen, started);
            navigation_show_companion_subpage(screen, /*from_card=*/true);
            refresh_visible_image_cards();
            if (companion_app_subpage_manual()) return;
          }
        }
        char request_id[24];
        snprintf(request_id, sizeof(request_id), "sub-%08lx",
                 static_cast<unsigned long>(companion_next_request_number()));
        if (companion_apple_shortcut_action(card->entity)) {
          run_apple_shortcut_card(static_cast<lv_obj_t *>(lv_event_get_target(event)),
                                  card->entity, request_id);
          return;
        }
        const bool invoked = invoke_saved_companion_card(*card, request_id, context->subpage_application,
          static_cast<lv_obj_t *>(lv_event_get_target(event)));
        if (!invoked) {
          ESP_LOGW("companion", "Action unavailable: %s", card->entity.c_str());
        } else if (!tap_sheet.empty()) {
          // Only for an action that was really sent (not while the computer
          // is locked or away).
          open_card_tap_sheet(tap_sheet, *card, static_cast<lv_obj_t *>(lv_event_get_target(event)), 0, true);
        }
      };
      if (companion_obs_momentary_action(config.entity))
        lv_obj_add_event_cb(slot.btn, action, LV_EVENT_PRESSED, click);
      else
        bind_immediate_button_action(slot.btn, action, click);
      break;
    }
    default:
      break;
  }
  return true;
}

inline bool basic_action_driver_handle_main_click(
    const Context &context, const ParsedCfg &config,
    int slot_number, lv_obj_t *button) {
  using Driver = card_runtime::CardDriverId;
  if (widget_card_driver(context)) {
    char request_id[24];
    snprintf(request_id, sizeof(request_id), "%08lx-%d",
             static_cast<unsigned long>(companion_next_request_number()), slot_number);
    widget_card_tap(config, request_id);
    return true;
  }
  if (!basic_action_driver_matches(context, config)) return false;
  switch (context.runtime.driver) {
    case Driver::COMPANION: {
      if (companion_metric_key_valid(config.entity) || companion_obs_status_card(config.entity)) break;
      char request_id[24];
      snprintf(request_id, sizeof(request_id), "%08lx-%d",
               static_cast<unsigned long>(companion_next_request_number()), slot_number);
      if (companion_apple_shortcut_action(config.entity)) {
        run_apple_shortcut_card(button, config.entity, request_id);
        break;
      }
      // With a sheet to show, this tap does not open the app's shortcut page.
      const std::string tap_sheet = companion_card_tap_sheet(config);
      if (companion_card_tap_only_opens_sheet(tap_sheet)) {
        espdesktop::sheets::open_by_name(tap_sheet.c_str());
        break;
      }
      if (tap_sheet.empty() && companion_app_shortcuts_enabled(config) && button &&
          companion_app_subpage_opens_on_press(config.entity)) {
        const auto started = esphome::millis();
        auto *screen = navigation_screen_for_button(button);
        if (screen && lv_obj_is_valid(screen)) {
          navigation_begin_page_open(screen, started);
          navigation_show_companion_subpage(screen, /*from_card=*/true);
          // The manual press opens the page of an already active app.
          if (companion_app_subpage_manual()) break;
        }
      }
      const bool invoked = invoke_saved_companion_card(config, request_id, {}, button);
      if (!invoked) {
        companion_cancel_action_result(request_id);
        ESP_LOGW("companion", "Action unavailable: %s", config.entity.c_str());
      } else if (!tap_sheet.empty()) {
        // Only for an action that was really sent (not while the computer is
        // locked or away).
        open_card_tap_sheet(tap_sheet, config, button, slot_number, true);
      }
      break;
    }
    default:
      break;
  }
  return true;
}

}  // namespace espdesktop::cards
