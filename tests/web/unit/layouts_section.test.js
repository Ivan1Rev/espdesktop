// Fork add-on (phase P9): the web editor's Layouts card helpers and its API
// client (requests, methods, headers, names).
const test = require("node:test");
const assert = require("node:assert/strict");
const path = require("node:path");
const { loadTypeScriptModule } = require("../../../scripts/load_typescript_module");
const api = loadTypeScriptModule(path.resolve(__dirname, "../../../src/webserver/application/settings_layouts_section.ts"));

const LISTING = {
  version: 1, storage: "panel", slots: 8, available: true, capacity_bytes: 53248, free_bytes: 45056,
  largest_free_bytes: 40832, max_layout_bytes: 53120, active: 1, last: 1, modified: false, current_saved: true,
  keep_name: "",
  layouts: [
    { slot: 1, name: "Work", bytes: 2318, cards: 16, pages: 2, active: true, modified: false,
      cells: ["aaaaaawaf", "wwwwwwwww"] },
    { slot: 3, name: "Layout 2", bytes: 400, cards: 3, pages: 1, active: false, modified: false, cells: ["aws......"] },
  ],
};

test("names follow the firmware's rule", () => {
  for (const good of ["Work", "Layout 3", "Work: 2 (old)", "A-b_c.d", "x".repeat(24)]) assert.ok(api.validLayoutName(good), good);
  for (const bad of ["", " Lead", "Trail ", "x".repeat(25), "50%", "A+B", "Café", "Quote\"", "Back\\slash"])
    assert.ok(!api.validLayoutName(bad), bad);
});

test("the listing is parsed and checked", () => {
  const listing = api.parseLayoutsListing(LISTING);
  assert.equal(listing.layouts.length, 2);
  assert.equal(listing.layouts[0].name, "Work");
  assert.deepEqual(listing.layouts[0].cells, ["aaaaaawaf", "wwwwwwwww"]);
  assert.equal(listing.active, 1);
  assert.equal(api.parseLayoutsListing({ available: true }), null);
  assert.equal(api.parseLayoutsListing({ available: true, layouts: [{ name: 3 }] }), null);
  assert.equal(api.parseLayoutsListing(null), null);
});

test("free slot, suggested name and file name", () => {
  const listing = api.parseLayoutsListing(LISTING);
  assert.equal(api.firstFreeLayoutSlot(listing), 2);
  // "Layout 3" (count + 1) is free; "Layout 2" is taken.
  assert.equal(api.suggestLayoutName(listing), "Layout 3");
  const full = { ...listing, layouts: Array.from({ length: 8 }, (_, i) => ({ ...listing.layouts[0], slot: i + 1, name: "L" + i })) };
  assert.equal(api.firstFreeLayoutSlot(full), 0);
  assert.equal(api.layoutFileName("Work: 2 (old)"), "Work--2--old-.espdesktop-layout");
});

test("the API client uses the documented requests", async () => {
  const calls = [];
  const respond = (body, status = 200) => ({ ok: status < 300, status, json: async () => body, blob: async () => "blob" });
  const get = async (input, init) => {
    calls.push(["GET", input, init]);
    if (input === "/api/v1/capabilities") return respond({ layouts: { path: "/api/v1/layouts" } });
    if (input === "/api/v1/layouts") return respond(LISTING);
    return respond({});
  };
  const write = async (input, init) => {
    calls.push([init.method, input, init]);
    if (input.includes("/9")) return respond({ error: "Layout slots are numbered 1 to 8" }, 404);
    return respond({ applied: 1, kept: "Main" });
  };
  const client = new api.LayoutsApi(get, write);
  assert.equal(await client.supported(), true);
  assert.equal((await client.list()).layouts.length, 2);
  await client.saveCurrent(2, "Gaming Night");
  await client.rename(2, "Chill");
  await client.upload(4, "Work copy", new Uint8Array([69, 80, 67, 70]));
  assert.deepEqual(await client.apply(1), { applied: 1, kept: "Main" });
  await client.remove(2);
  await assert.rejects(client.apply(9), /numbered 1 to 8/);
  const writes = calls.filter(([method]) => method !== "GET").map(([method, url, init]) => [method, url, init.headers["Content-Type"]]);
  assert.deepEqual(writes, [
    ["PUT", "/api/v1/layouts/2?name=Gaming%20Night", "application/x-www-form-urlencoded"],
    ["PUT", "/api/v1/layouts/2?rename=1&name=Chill", "application/x-www-form-urlencoded"],
    ["PUT", "/api/v1/layouts/4?import=1&name=Work%20copy", "application/vnd.espdesktop.panel-config"],
    ["POST", "/api/v1/layouts/1/apply", "application/x-www-form-urlencoded"],
    ["POST", "/api/v1/layouts/2/delete", "application/x-www-form-urlencoded"],
    ["POST", "/api/v1/layouts/9/apply", "application/x-www-form-urlencoded"],
  ]);
});

test("a panel without layouts hides the card", async () => {
  const client = new api.LayoutsApi(async () => ({ ok: true, status: 200, json: async () => ({ api: { version: 1 } }) }),
    async () => { throw new Error("no writes"); });
  assert.equal(await client.supported(), false);
});
