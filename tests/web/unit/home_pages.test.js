// Fork add-on: several home pages (pages 2.. are folder pages owned by hidden
// root cards with the "home_page" flag, root slots 29..32).
const test = require("node:test");
const assert = require("node:assert/strict");
const path = require("node:path");
const { loadTypeScriptModule } = require("../../../scripts/load_typescript_module");
const load = name => loadTypeScriptModule(path.resolve(__dirname, "../../../src/webserver", name));
const conversion = load("model/panel_config_conversion.ts");
const { NativeLayoutDraft } = load("model/native_layout_draft.ts");
const homePages = load("model/home_pages.ts");
const keys = load("model/page_keys.ts");
const model = load("model/index.ts");
const transfer = load("model/page_card_transfer.ts");
const editor = load("features/page_editor.ts");

const grid = { slots: 9, columns: 3 };
const card = (entity, label) => ({ entity, label, icon: "Auto", icon_on: "Auto", sensor: "", unit: "", type: "", precision: "", options: "" });
const start = () => conversion.encodePanelPageDocument({
  deviceProfile: "guition-esp32-s3-4848s040",
  buttons: { 1: "light.a;Lamp;;;;;", 2: ";Folder;;;;;subpage" },
  subpages: { 2: "B,1|light.b:Inside" },
  settings: { button_order: "1,2" },
});
const snapshot = bytes => conversion.decodePanelPageSnapshot(bytes);

test("pages are added after the last one, kept contiguous and limited to five", () => {
  const draft = new NativeLayoutDraft(start());
  assert.equal(homePages.addHomePage(draft), 29);
  assert.equal(homePages.addHomePage(draft), 30);
  draft.writePage(29, { order: "1w,,2", cards: [card("light.c", "Wide"), card("light.d", "Second")] });
  const saved = snapshot(draft.finish());
  const owner = saved.layout.rootCards.find(root => root.slot === 29);
  assert.equal(owner.config.type, "subpage");
  assert.ok(keys.isHomePageOwnerCard(owner.config));
  assert.deepEqual(keys.homePageKeys(saved.layout.rootCards.reduce((all, root) => { all[root.slot - 1] = root.config; return all; }, [])), [29, 30]);
  assert.equal(saved.document.settings.button_order, "1,2", "page 1 is untouched");
  const more = new NativeLayoutDraft(draft.finish());
  homePages.addHomePage(more); homePages.addHomePage(more);
  assert.throws(() => homePages.addHomePage(more), /at most 5/);
});

test("a home page grid has no Back cell", () => {
  const page = { order: ["1w", "", "2"], buttons: [card("a", "A"), card("b", "B")], homePage: true };
  const placed = model.buildSubpageGrid(page, 9, 3);
  assert.deepEqual(placed.grid.slice(0, 4), [1, -1, 2, 0]);
  assert.equal(placed.grid.includes(-2), false);
  assert.deepEqual(model.serializeSubpageGrid(placed.grid, placed.sizes), ["1w", "", "2"]);
});

test("the editor document marks pages 2.. and keeps them when reloading", () => {
  const draft = new NativeLayoutDraft(start());
  homePages.addHomePage(draft);
  draft.writePage(29, { order: "1", cards: [card("light.c", "Clock")] });
  const saved = snapshot(draft.finish());
  const codec = { normalizeButtonConfig: model.cloneCardConfig, parseButtonConfig: model.parseRawButtonConfig,
    parseSubpageConfig: value => model.parseRawSubpageConfig(value, code => code),
    buildSubpageGrid: page => Object.assign(page, model.buildSubpageGrid(page, 9, 3)) };
  const document = editor.preparePageEditorDocument(saved.document, 9, codec, saved.layout);
  assert.deepEqual(document.homePages, [29]);
  assert.equal(document.subpages[29].homePage, true);
  assert.equal(document.subpages[29].grid[0], 1);
  assert.equal(editor.restoredEditorPage(29, document), 29);
  assert.equal(editor.restoredEditorPage(keys.childPageKey(29, 1), document), null, "a plain card is not a folder");
});

test("cards move between pages with their folders; page order and deletion follow the owner slot", () => {
  let draft = new NativeLayoutDraft(start());
  homePages.addHomePage(draft); homePages.addHomePage(draft);
  draft.writePage(29, { order: "1", cards: [card("light.c", "Page two")] });
  draft.writePage(30, { order: "1", cards: [card("light.e", "Page three")] });
  let saved = snapshot(draft.finish());
  // Move the folder (with its page) from page 1 to page 2 in one transaction.
  const captured = transfer.captureNativePageCards(saved.document, saved.layout, 0, [2], grid);
  draft = new NativeLayoutDraft(draft.finish());
  transfer.deleteNativePageCards(draft, captured.origin, grid);
  transfer.pasteNativePageCards(draft, 29, 0, captured.entries, grid, undefined, true);
  saved = snapshot(draft.finish());
  const two = saved.layout.pages.find(page => page.key === 29);
  assert.equal(two.order, "1,2");
  assert.equal(two.cards[1].config.label, "Folder");
  assert.equal(saved.layout.pages.find(page => page.key === keys.childPageKey(29, 2)).cards[0].config.label, "Inside");
  assert.equal(saved.document.settings.button_order, "1");
  // Reorder: page 2 becomes page 3; its folder follows.
  draft = new NativeLayoutDraft(draft.finish());
  assert.equal(homePages.moveHomePage(draft, 29, 1), 30);
  saved = snapshot(draft.finish());
  assert.equal(saved.layout.pages.find(page => page.key === 29).cards[0].config.label, "Page three");
  assert.equal(saved.layout.pages.find(page => page.key === keys.childPageKey(30, 2)).cards[0].config.label, "Inside");
  // Delete page 2: page 3 moves up.
  draft = new NativeLayoutDraft(draft.finish());
  homePages.deleteHomePage(draft, 29);
  saved = snapshot(draft.finish());
  assert.equal(saved.layout.pages.find(page => page.key === 29).cards[0].config.label, "Page two");
  assert.equal(saved.layout.pages.some(page => page.key === 30), false);
  assert.equal(saved.layout.rootCards.some(root => root.slot === 30), false);
});
