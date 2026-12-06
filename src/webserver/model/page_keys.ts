import type { CardConfig } from "../contracts/types";
import { configOptionEnabled } from "./config_primitives";
/** Editor page paths are independent of native wire identities. */
export const PAGE_OWNER_SLOTS = 32;
export const MAX_PAGE_DEPTH = 2;
const MAX_PAGE_KEY = PAGE_OWNER_SLOTS + PAGE_OWNER_SLOTS * PAGE_OWNER_SLOTS;

export function pageDepth(key: number): number {
  if (!Number.isInteger(key) || key < 0 || key > MAX_PAGE_KEY) throw new Error("Invalid page path");
  return key === 0 ? 0 : key <= PAGE_OWNER_SLOTS ? 1 : 2;
}
export function childPageKey(parent: number, slot: number): number {
  if (!Number.isInteger(slot) || slot < 1 || slot > PAGE_OWNER_SLOTS) throw new Error("Invalid folder slot");
  const depth = pageDepth(parent);
  if (depth >= MAX_PAGE_DEPTH) throw new Error("Subpages can be at most two levels deep");
  return parent === 0 ? slot : PAGE_OWNER_SLOTS + (parent - 1) * PAGE_OWNER_SLOTS + slot;
}
export function parentPageKey(key: number): number {
  return pageDepth(key) < 2 ? 0 : Math.floor((key - PAGE_OWNER_SLOTS - 1) / PAGE_OWNER_SLOTS) + 1;
}
export function pageOwnerSlot(key: number): number {
  if (key === 0) throw new Error("Home has no owner card");
  return pageDepth(key) === 1 ? key : (key - PAGE_OWNER_SLOTS - 1) % PAGE_OWNER_SLOTS + 1;
}

// ── Fork add-on: several home pages ─────────────────────────────────────────
// Page 1 is the root page. Pages 2..5 are ordinary folder pages owned by
// hidden root cards (type "subpage" with the flag option "home_page") in the
// root slots above every device's visible grid (29..32). They have no Back
// cell, so their order uses the root page's format. Pages are numbered by
// owner slot; the editor keeps them contiguous from slot 29.

export const HOME_PAGE_OPTION = "home_page";
export const MAX_HOME_PAGES = 5;
export const HOME_PAGE_FIRST_OWNER_SLOT = PAGE_OWNER_SLOTS - (MAX_HOME_PAGES - 2);

export function isHomePageOwnerSlot(slot: number): boolean {
  return Number.isInteger(slot) && slot >= HOME_PAGE_FIRST_OWNER_SLOT && slot <= PAGE_OWNER_SLOTS;
}
export function isHomePageOwnerCard(card: Partial<CardConfig> | null | undefined): boolean {
  return !!card && card.type === "subpage" && configOptionEnabled(card.options, HOME_PAGE_OPTION);
}
/** Page keys of the extra home pages (pages 2..), in page order. */
export function homePageKeys(rootCards: readonly (Partial<CardConfig> | null | undefined)[] | null | undefined): number[] {
  const keys: number[] = [];
  for (let slot = HOME_PAGE_FIRST_OWNER_SLOT; slot <= PAGE_OWNER_SLOTS; ++slot)
    if (isHomePageOwnerCard(rootCards?.[slot - 1])) keys.push(slot);
  return keys;
}
export function isHomePageKey(key: number | null | undefined,
    rootCards: readonly (Partial<CardConfig> | null | undefined)[] | null | undefined): boolean {
  return !!key && isHomePageOwnerSlot(key) && isHomePageOwnerCard(rootCards?.[key - 1]);
}
/** The owner card written for a new extra home page. */
export function homePageOwnerCard(): CardConfig {
  return { entity: "", label: "", icon: "Auto", icon_on: "Auto", sensor: "", unit: "",
    type: "subpage", precision: "", options: HOME_PAGE_OPTION };
}
