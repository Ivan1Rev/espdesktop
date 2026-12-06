"use strict";
// Add-on (app pop-ups): the app_sheet option of Companion app cards, the sheet
// the display shows when the card is tapped besides opening the app.
const { test } = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { loadTypeScriptModule } = require("../../../scripts/load_typescript_module");

const ROOT = path.resolve(__dirname, "../../..");
const VALUES = ["off", "default", "now_playing", "claude_usage", "trading"];

test("the contract declares app_sheet on Companion cards, off by default", () => {
  const contract = JSON.parse(fs.readFileSync(path.join(ROOT, "product/v2/cards/companion.json"), "utf8"));
  const option = contract.options.find((entry) => entry.name === "app_sheet");
  assert.deepEqual(option.values, VALUES);
  assert.equal(option.kind, "choice");
  assert.equal(option.defaultValue, "off");
  assert.equal(option.omitDefault, true);
  assert.equal(contract.normalization.canonicalOptionOrder.at(-1), "app_sheet");
});

test("app cards keep a known sheet; off, unknown values and other card modes drop it", () => {
  const api = loadTypeScriptModule("src/webserver/application/companion_shortcut_folder.ts");
  const options = loadTypeScriptModule("src/webserver/model/config_primitives.ts");
  assert.deepEqual(api.COMPANION_APP_SHEET_CHOICES.map(([value]) => value), VALUES);
  assert.deepEqual(api.COMPANION_APP_SHEET_CHOICES.map(([, label]) => label),
    ["Off (only open the app)", "App pop-up", "Music player", "Claude usage", "TradingView chart"]);

  // The owner's Spotify card: everything else on it stays exactly as it was.
  const spotify = { type: "companion", entity: "linux.spotify", sensor: "",
    options: "app_shortcuts,app_shortcuts_tabs=0%7C3%7C2%7C6%7C16,card_off_color=313131" };
  const before = api.normalizeCompanionCardOptions(spotify);
  const withSheet = { ...spotify, options: options.setConfigOptionValue(spotify.options, "app_sheet", "now_playing") };
  const saved = api.normalizeCompanionCardOptions(withSheet);
  assert.equal(api.companionAppSheet(withSheet), "now_playing");
  assert.equal(options.configOptionValue(saved, "app_sheet"), "now_playing");
  assert.equal(options.setConfigOptionValue(saved, "app_sheet", ""), before, "only app_sheet differs");
  assert.equal(api.normalizeCompanionCardOptions({ ...spotify, options: saved }), saved, "saving again changes nothing");

  for (const value of VALUES.slice(1)) {
    const card = { type: "companion", entity: "linux.kitty", sensor: "", options: "app_sheet=" + value };
    assert.equal(api.normalizeCompanionCardOptions(card), "app_sheet=" + value);
    assert.equal(api.companionAppSheet(card), value);
  }
  for (const value of ["off", "lyrics", "", "NOW_PLAYING"]) {
    const card = { type: "companion", entity: "linux.kitty", sensor: "", options: "app_sheet=" + value };
    assert.equal(api.normalizeCompanionCardOptions(card), "", "dropped: " + value);
    assert.equal(api.companionAppSheet(card), "");
  }
  assert.equal(api.companionAppSheet(null), "");
  // Not an app card: a web address, a keyboard shortcut.
  for (const card of [
    { type: "companion", entity: "system.default_browser", sensor: "url.https://example.com", options: "app_sheet=now_playing" },
    { type: "companion", entity: "shortcut.command+t", sensor: "", options: "app_sheet=now_playing" },
  ]) {
    assert.equal(options.configOptionValue(api.normalizeCompanionCardOptions(card), "app_sheet"), "");
  }
});

test("the firmware and the editor know the same sheets", () => {
  const parser = fs.readFileSync(path.join(ROOT, "components/espdesktop/button_grid_config_parser.h"), "utf8");
  const start = parser.indexOf("inline std::string companion_app_sheet(");
  assert.ok(start > 0, "the firmware's reader of the option");
  const body = parser.slice(start, parser.indexOf("\n}", start));
  const known = [...body.matchAll(/value == "([a-z_]+)"/g)].map((match) => match[1]);
  assert.deepEqual(known, VALUES.slice(1), "the firmware's list of sheets");
  assert.match(parser, /add_token\("app_sheet=" \+ sheet\)/);

  const editor = fs.readFileSync(path.join(ROOT, "src/webserver/cards/companion.ts"), "utf8");
  assert.match(editor, /fieldLabel\("Pop-up on the panel", appSheetSelect\.id\)/);
  assert.match(editor, /appSheetField\.style\.display = mode === "app" \? "" : "none";/);
  // The sheets this firmware can open are registered under the option's value.
  const api = loadTypeScriptModule("src/webserver/application/companion_shortcut_folder.ts");
  // "default" is the sheet named "app" (filled from the card by
  // open_default_app_sheet in button_grid_basic_action_driver.h).
  const SHEET_FILES = {
    now_playing: ["now_playing_sheet.cpp", /constexpr const char \*PLAYER_NAME = "now_playing";/],
    default: ["app_sheet.cpp", /def\.name = "app";/],
    claude_usage: ["claude_usage_sheet.cpp", /def\.name = "claude_usage";/],
    trading: ["trading_sheet.cpp", /def\.name = "trading";/],
  };
  for (const built of api.COMPANION_APP_SHEETS_BUILT) {
    assert.ok(VALUES.includes(built));
    const [file, pattern] = SHEET_FILES[built];
    assert.match(fs.readFileSync(path.join(ROOT, "components/espdesktop/sheets", file), "utf8"), pattern, built);
  }
  assert.deepEqual([...api.COMPANION_APP_SHEETS_BUILT].sort(), VALUES.slice(1).sort());
});
