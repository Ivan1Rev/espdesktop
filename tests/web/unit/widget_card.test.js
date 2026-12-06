"use strict";
// Fork add-on (phases P4E / P4E-finish): the `widget` card type in the web
// editor: its options (the same rules as the firmware's widget_card_logic.h,
// checked against the shared fixtures), the "Choose Card" tiles and which
// cards show a pop-up picture in the screen preview.
const { test } = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { loadTypeScriptModule } = require("../../../scripts/load_typescript_module");

const ROOT = path.resolve(__dirname, "../../..");

test("the web options follow the contract's kinds, in order", () => {
  const contract = JSON.parse(fs.readFileSync(path.join(ROOT, "product/v2/cards/widget.json"), "utf8"));
  const values = contract.options.find((entry) => entry.name === "widget_kind").values;
  const api = loadTypeScriptModule("src/webserver/application/config_widget_options.ts");
  assert.deepEqual(api.WIDGET_KINDS.map((kind) => kind.value), values);
  assert.deepEqual(api.WIDGET_KINDS.filter((kind) => kind.built).map((kind) => kind.value),
    ["now_playing", "tools", "clock", "clock_analog", "weather", "date", "performance", "settings", "timer",
      "layouts"]);
});

test("normalisation matches the shared fixtures", () => {
  const api = loadTypeScriptModule("src/webserver/application/config_widget_options.ts");
  const fixtures = JSON.parse(fs.readFileSync(
    path.join(ROOT, "common/config/widget_card_normalization_fixtures.json"), "utf8"));
  for (const fixture of fixtures) {
    const options = decodeURIComponent(fixture.input.split(",").slice(8).join(","));
    const colours = options.split(",").filter((token) => token.startsWith("card_"));
    const normalised = [api.normalizeWidgetOptions(options), ...colours].filter(Boolean).join(",");
    assert.equal(normalised, fixture.expected.options, fixture.name);
  }
  assert.equal(api.setWidgetOption("widget_kind=tools", "widget_kind", "timer"), "widget_kind=timer");
  assert.equal(api.setWidgetOption("widget_kind=now_playing", "widget_app", "linux.spotify"),
    "widget_kind=now_playing,widget_app=linux.spotify");
});

test("Choose Card offers one tile per built kind and nothing for the others", () => {
  const api = loadTypeScriptModule("src/webserver/application/config_widget_options.ts");
  assert.deepEqual(api.WIDGET_PICKER_TILES.map((tile) => [tile.kind, tile.label]),
    [["now_playing", "Music"], ["timer", "Timer"], ["tools", "Games & tools"], ["clock", "Clock"],
      ["clock_analog", "Analog clock"], ["date", "Date"], ["weather", "Weather"], ["performance", "Performance"],
      ["settings", "Settings"], ["layouts", "Layouts"]]);
  const built = new Set(api.WIDGET_KINDS.filter((kind) => kind.built).map((kind) => kind.value));
  for (const tile of api.WIDGET_PICKER_TILES) assert.ok(built.has(tile.kind), tile.kind);
  assert.equal(api.WIDGET_PICKER_TILES[0].description, "Song, artist and cover from Spotify, SoundCloud, YouTube Music, Apple Music and other players; tap opens the player.");
});

test("the performance widget preview follows the firmware's layouts (phase P7)", () => {
  const api = loadTypeScriptModule("src/webserver/cards/widget_performance_preview.ts");
  assert.equal(api.performancePreviewLayout(1, 1), "compact");
  assert.equal(api.performancePreviewLayout(1, 2), "compact");
  assert.equal(api.performancePreviewLayout(2, 1), "wide");
  assert.equal(api.performancePreviewLayout(3, 1), "wide");
  assert.equal(api.performancePreviewLayout(2, 2), "large");
  const colours = { text: "#ffffff", background: "transparent" };
  assert.match(api.performancePreviewHtml(1, 1, colours), /Processor/);
  const wide = api.performancePreviewHtml(2, 1, colours);
  assert.match(wide, /CPU temp/);
  assert.match(wide, />GPU</);
  assert.match(api.performancePreviewHtml(2, 2, colours), /NETWORK/);
});

test("cards with a panel pop-up get a preview picture", () => {
  const api = loadTypeScriptModule("src/webserver/application/sheet_preview.ts");
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=now_playing" }), "now_playing");
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=timer" }), "timer");
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=settings" }), "settings");
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=tools" }), null);
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=clock" }), "calendar");
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=clock_analog" }), "calendar");
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=date" }), "calendar");
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=performance" }), "performance");
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=weather" }), "weather");
  assert.equal(api.sheetPreviewKindForCard({ type: "companion", sensor: "",
    options: "app_shortcuts,card_off_color=313131,app_sheet=now_playing" }), "now_playing");
  assert.equal(api.sheetPreviewKindForCard({ type: "companion", sensor: "", options: "app_shortcuts" }), null);
  assert.equal(api.sheetPreviewKindForCard({ type: "companion", sensor: "", options: "app_sheet=default" }), "app");
  assert.equal(api.sheetPreviewKindForCard({ type: "companion", sensor: "", options: "app_sheet=claude_usage" }),
    "claude_usage");
  assert.equal(api.sheetPreviewKindForCard({ type: "companion", sensor: "", options: "app_sheet=trading" }), "trading");
  assert.equal(api.sheetPreviewKindForCard({ type: "companion", sensor: "", options: "app_sheet=bogus" }), null);
  assert.equal(api.sheetPreviewKindForCard({ type: "companion", sensor: "url.x", options: "app_sheet=default" }), null);
  assert.equal(api.sheetPreviewKindForCard(null), null);
});

// Phase P1b: the clock, analog clock and date previews follow the firmware
// (widget_card_logic.h clock_parts / choose_clock_layout, widget_clock*.cpp).
test("clock previews: texts like the panel", () => {
  const api = loadTypeScriptModule("src/webserver/cards/widget_clock_preview.ts");
  const at = new Date(2026, 11, 2, 14, 34, 7);  // Wednesday 2 December 2026
  assert.deepEqual({ ...api.clockText(at, false, false) }, { main: "14:34", seconds: ":07", suffix: "" });
  assert.deepEqual({ ...api.clockText(at, true, true) }, { main: "2:34", seconds: ":07", suffix: "PM" });
  assert.equal(api.clockText(new Date(2026, 0, 1, 0, 5, 0), true, true).main, "12:05");
  assert.equal(api.dateText(at, "long"), "Wednesday 2 December");
  assert.equal(api.dateText(at, "short"), "Wed 2 Dec");
  assert.equal(api.dateText(at, "caps"), "WED");
  assert.equal(api.dateText(at, "month_year"), "December 2026");
});

test("clock previews: wide puts the seconds after the time, one column under it", () => {
  const api = loadTypeScriptModule("src/webserver/cards/widget_clock_preview.ts");
  const wide = api.clockPreviewLayout(2, 1, true, true, true);
  assert.equal(wide.tier.main, 60);
  assert.equal(wide.stacked, false);
  assert.equal(wide.longDate, true);
  const narrow = api.clockPreviewLayout(1, 1, true, true, true);
  assert.equal(narrow.tier.main, 40);
  assert.equal(narrow.stacked, true);
  assert.equal(narrow.longDate, false);
  const big = api.clockPreviewLayout(2, 2, false, false, true);
  assert.ok(big.tier.main >= 70);
  const at = new Date(2026, 11, 2, 14, 34, 7);
  const html = api.clockPreviewHtml(2, 1, { seconds: true, amPm: true, date: true }, false,
    { text: "#ffffff", background: "transparent" }, at);
  assert.match(html, /data-part="main"[^>]*>2:34</);
  assert.match(html, /data-part="seconds"[^>]*>:07</);
  assert.match(html, /data-part="suffix"[^>]*>PM</);
  assert.match(html, /Wednesday 2 December/);
  const analog = api.analogPreviewHtml(1, 1, { seconds: true, date: true },
    { text: "#ffffff", background: "transparent" }, at);
  assert.match(analog, /data-hand="second"/);
  assert.doesNotMatch(analog, /WED/);  // the date only shows on a wide card
  assert.match(api.analogPreviewHtml(2, 1, { seconds: false, date: true },
    { text: "#ffffff", background: "transparent" }, at), /WED/);
  const date = api.datePreviewHtml(1, 1, { text: "#ffffff", background: "transparent" }, at);
  assert.match(date, />WED</);
  assert.match(date, /data-part="day"[^>]*>2</);
  assert.match(date, />December</);
});

// Phase P3: the weather widget preview follows widget_weather.cpp's three
// arrangements and says it is a sample.
test("weather preview: small, wide with tomorrow, 2 x 2 with three days", () => {
  const api = loadTypeScriptModule("src/webserver/cards/widget_weather_preview.ts");
  assert.equal(api.weatherPreviewLayout(1, 1), "compact");
  assert.equal(api.weatherPreviewLayout(2, 1), "wide");
  assert.equal(api.weatherPreviewLayout(2, 2), "large");
  assert.equal(api.weatherPreviewLayout(1, 2), "compact");
  const colours = { text: "#ffffff", background: "transparent" };
  // Phase N15: minimal by default (temperature + place), details on request.
  for (const [cols, rows] of [[1, 1], [2, 1], [2, 2]]) {
    const minimal = api.weatherPreviewHtml(cols, rows, colours);
    assert.match(minimal, />24\u00b0</);
    assert.match(minimal, />London</);
    assert.doesNotMatch(minimal, /Tomorrow|Sunny/);
  }
  const small = api.weatherPreviewHtml(1, 1, colours, true);
  assert.match(small, /mdi-weather-sunny/);
  assert.match(small, />Sunny</);
  assert.doesNotMatch(small, /Tomorrow/);
  const wide = api.weatherPreviewHtml(2, 1, colours, true);
  assert.match(wide, /Sunny \u00b7 26\u00b0 \/ 18\u00b0/);
  assert.match(wide, />Tomorrow</);
  assert.match(wide, /Sample weather/);
  const large = api.weatherPreviewHtml(2, 2, colours, true);
  assert.match(large, />Yesterday</);
  assert.match(large, />Today</);
  assert.match(large, />Tomorrow</);
});
