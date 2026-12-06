// Fork add-on: several home pages (pages 2..5) on top of the native page graph.
// See page_keys.ts for the saved representation.
import type { NativeLayoutDraft } from "./native_layout_draft";
import { PanelConfigError } from "./panel_config";
import { isEmptyCardConfig } from "./card";
import {
  HOME_PAGE_FIRST_OWNER_SLOT, MAX_HOME_PAGES, PAGE_OWNER_SLOTS, homePageKeys, homePageOwnerCard,
} from "./page_keys";

type HomePageDraft = Pick<NativeLayoutDraft, "readPage" | "writeRootCard" | "removeRootCard" | "swapRootSlots">;

/** Page keys of pages 2.. in the draft, in page order. */
export function draftHomePageKeys(draft: Pick<NativeLayoutDraft, "readPage">): number[] {
  return homePageKeys(draft.readPage(0)?.cards ?? []);
}

function slotFree(draft: HomePageDraft, slot: number): boolean {
  const card = draft.readPage(0)?.cards[slot - 1];
  return !card || isEmptyCardConfig(card);
}

/** Keep the owners contiguous from the first owner slot where those slots are free. */
function compact(draft: HomePageDraft): void {
  draftHomePageKeys(draft).forEach((key, index) => {
    const target = HOME_PAGE_FIRST_OWNER_SLOT + index;
    if (key !== target && slotFree(draft, target)) draft.swapRootSlots(key, target);
  });
}

/** Add an empty page after the last one. Returns its page key. */
export function addHomePage(draft: HomePageDraft): number {
  compact(draft);
  const keys = draftHomePageKeys(draft);
  if (keys.length + 1 >= MAX_HOME_PAGES) throw new PanelConfigError(`The panel can show at most ${MAX_HOME_PAGES} home pages.`);
  let slot = keys.length ? keys[keys.length - 1]! + 1 : HOME_PAGE_FIRST_OWNER_SLOT;
  while (slot <= PAGE_OWNER_SLOTS && !slotFree(draft, slot)) ++slot;
  if (slot > PAGE_OWNER_SLOTS) throw new PanelConfigError("There is no free place for another home page.");
  draft.writeRootCard(slot, homePageOwnerCard());
  return slot;
}

/** Delete a page (2..) with its cards and folders; later pages move up. */
export function deleteHomePage(draft: HomePageDraft, key: number): void {
  if (!draftHomePageKeys(draft).includes(key)) throw new PanelConfigError("That home page no longer exists.");
  draft.removeRootCard(key);
  compact(draft);
}

/** Swap a page (2..) with its neighbour. Returns the page key it now has. */
export function moveHomePage(draft: HomePageDraft, key: number, delta: -1 | 1): number {
  const keys = draftHomePageKeys(draft);
  const index = keys.indexOf(key);
  if (index < 0) throw new PanelConfigError("That home page no longer exists.");
  const other = keys[index + delta];
  if (other === undefined) return key;
  draft.swapRootSlots(key, other);
  return other;
}
