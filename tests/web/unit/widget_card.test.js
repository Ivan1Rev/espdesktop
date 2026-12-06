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
    ["now_playing", "tools", "timer"]);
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
    [["now_playing", "Spotify"], ["timer", "Timer"], ["tools", "Games & tools"]]);
  const built = new Set(api.WIDGET_KINDS.filter((kind) => kind.built).map((kind) => kind.value));
  for (const tile of api.WIDGET_PICKER_TILES) assert.ok(built.has(tile.kind), tile.kind);
  assert.equal(api.WIDGET_PICKER_TILES[0].description, "Album cover and song; tap opens the player on the panel.");
});

test("cards with a panel pop-up get a preview picture", () => {
  const api = loadTypeScriptModule("src/webserver/application/sheet_preview.ts");
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=now_playing" }), "now_playing");
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=timer" }), "timer");
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=tools" }), null);
  assert.equal(api.sheetPreviewKindForCard({ type: "widget", options: "widget_kind=clock" }), null);
  assert.equal(api.sheetPreviewKindForCard({ type: "companion", sensor: "",
    options: "app_shortcuts,card_off_color=313131,app_sheet=now_playing" }), "now_playing");
  assert.equal(api.sheetPreviewKindForCard({ type: "companion", sensor: "", options: "app_shortcuts" }), null);
  assert.equal(api.sheetPreviewKindForCard(null), null);
});
