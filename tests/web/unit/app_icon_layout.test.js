"use strict";
const { test } = require("node:test");
const assert = require("node:assert/strict");
const { loadTypeScriptModule } = require("../../../scripts/load_typescript_module");
const { appIconArtworkInsets, appIconCenteredOffset, appIconFitSide } = loadTypeScriptModule("src/webserver/model/app_icon_layout.ts");

test("app artwork aligns past transparent margins and shadows without moving tightly bounded icons", () => {
  const alpha = new Uint8Array(64);
  assert.deepEqual(appIconArtworkInsets(alpha, 8), { left: 0, top: 0 });
  alpha.fill(255);
  assert.deepEqual(appIconArtworkInsets(alpha, 8), { left: 0, top: 0 });
  alpha.fill(0);
  alpha[1] = 20;
  for (let y = 3; y < 7; y++)
    for (let x = 2; x < 6; x++) alpha[y * 8 + x] = 255;
  assert.deepEqual(appIconArtworkInsets(alpha, 8), { left: 2, top: 3 });
  assert.deepEqual(appIconArtworkInsets(alpha.map(value => value / 4), 8), { left: 2, top: 3 });
});

test("icons fit above zero, one and two label lines, without overlapping the label", () => {
  for (const [labelHeight, expected] of [[0, 100], [20, 75], [40, 55]])
    assert.equal(appIconFitSide(100, 100, labelHeight, 5, 1, 1), expected);
  assert.equal(appIconFitSide(200, 100, 40, 5, 1, 1), 55);
  assert.equal(appIconFitSide(100, 200, 40, 5, 1, 1), 100);
  assert.equal(appIconFitSide(100, 100, 40, 5, 0.5, 0.5), 110);
  assert.equal(appIconFitSide(100, 40, 40, 5, 1, 1), 1);
});

test("centre card content centres the visible artwork across the card and above the label", () => {
  // Same cases as the firmware centered_artwork_offset host test.
  assert.deepEqual(appIconCenteredOffset(100, 100, 20, 5, 75, 75), { x: 12.5, y: 0 });
  assert.deepEqual(appIconCenteredOffset(200, 100, 0, 5, 100, 100), { x: 50, y: 0 });
  assert.deepEqual(appIconCenteredOffset(100, 200, 40, 5, 100, 100), { x: 0, y: 27.5 });
  assert.deepEqual(appIconCenteredOffset(100, 100, 20, 5, 40, 40), { x: 30, y: 17.5 });
  // A padded canvas is centred by its artwork: 110px canvas, 55px artwork.
  assert.deepEqual(appIconCenteredOffset(100, 100, 40, 5, 110 * 0.5, 110 * 0.5), { x: 22.5, y: 0 });
  // Artwork larger than the free space keeps the stock position.
  assert.deepEqual(appIconCenteredOffset(100, 100, 20, 5, 300, 300), { x: 0, y: 0 });
});
