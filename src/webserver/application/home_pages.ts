// Fork add-on: several home pages. A page selector above the screen preview
// ("1 2 3 +"), page actions (move left / right, delete), "Move to page" for
// cards, and the page dots in the preview. Pages 2.. are saved as folder pages
// owned by hidden root cards (model/page_keys.ts); every change is one native
// transaction through the card-transfer feature.
import { state } from "../state/app_instance";
import { isEmptyCardConfig } from "../model/card";
import { MAX_HOME_PAGES, pageDepth, parentPageKey } from "../model/page_keys";
import { addHomePage, deleteHomePage, moveHomePage } from "../model/home_pages";
import type { NativePageTransfersFeature } from "./native_page_transfers";
import type { ConfigCodecFeature } from "./config_codec";
import type { ControlsShellFeature } from "./controls_shell";
import type { UiRuntimeState } from "./state";

export interface HomePagesFeature {
  /** Pages can be added, moved and deleted (native layout, writable). */
  editable(): boolean;
  /** Number of home pages, page 1 included. */
  count(): number;
  /** 0-based home page the editor shows (or that the open folder belongs to). */
  currentIndex(): number;
  /** The editor shows a home page (not a folder). */
  homeView(): boolean;
  select(index: number): void;
  add(): Promise<void>;
  remove(index: number): Promise<void>;
  move(index: number, delta: -1 | 1): Promise<void>;
  moveCards(slots: readonly number[], targetIndex: number): Promise<void>;
  render(): void;
}

export function createHomePagesFeature(options: {
  document: Document;
  window: Window;
  runtime: UiRuntimeState;
  transfers: Pick<NativePageTransfersFeature, "available" | "editPages" | "moveToPage">;
  codec: Pick<ConfigCodecFeature, "enterSubpage" | "getSubpage">;
  shell: Pick<ControlsShellFeature, "isConfigLocked" | "showBanner">;
  displayDemo?: boolean;
  renderPreview(): void;
  renderButtonSettings(): void;
}): HomePagesFeature {
  const { document, runtime } = options;
  const els = runtime.els as any;
  let busy = false;

  const keys = () => state.homePageKeys;
  const count = () => 1 + keys().length;
  const keyOf = (index: number) => index <= 0 ? null : keys()[index - 1] ?? null;
  function currentIndex(): number {
    let page = state.editingSubpage;
    if (!page) return 0;
    if (pageDepth(page) === 2) page = parentPageKey(page);
    const index = keys().indexOf(page);
    return index < 0 ? 0 : index + 1;
  }
  const homeView = () => state.editingSubpage == null || keys().includes(state.editingSubpage);
  const editable = () => !options.displayDemo && !state.nativeConfigReadOnly && options.transfers.available();

  function select(index: number): void {
    if (index < 0 || index >= count()) return;
    state.sheetPreview = null;
    const key = keyOf(index);
    if (key) {
      options.codec.enterSubpage(key);
      return;
    }
    state.editingSubpage = null;
    state.subpageSelectedSlots = [];
    state.subpageLastClicked = -1;
    options.renderPreview();
    options.renderButtonSettings();
  }

  async function edit(action: () => Promise<boolean>): Promise<boolean> {
    if (busy || options.shell.isConfigLocked() || !editable()) return false;
    busy = true;
    try { return await action(); } finally { busy = false; render(); }
  }
  function show(key: number | null): void {
    if (key && !keys().includes(key)) state.homePageKeys = [...keys(), key].sort((a, b) => a - b);
    select(key ? keys().indexOf(key) + 1 : 0);
  }

  async function add(): Promise<void> {
    if (count() >= MAX_HOME_PAGES) {
      options.shell.showBanner(`The panel can show at most ${MAX_HOME_PAGES} home pages.`, "warning");
      return;
    }
    let created = 0;
    if (await edit(() => options.transfers.editPages(draft => { created = addHomePage(draft); }))) show(created);
  }
  async function remove(index: number): Promise<void> {
    const key = keyOf(index);
    if (!key) return;
    const cards = options.codec.getSubpage(key).buttons.filter((card: any) => !isEmptyCardConfig(card)).length;
    if (cards && !options.window.confirm(`Delete page ${index + 1} and the ${cards} card${cards === 1 ? "" : "s"} on it? ` +
        "Folders on that page are deleted too. This cannot be undone.")) return;
    if (await edit(() => options.transfers.editPages(draft => deleteHomePage(draft, key))))
      show(keyOf(index - 1));
  }
  async function move(index: number, delta: -1 | 1): Promise<void> {
    const key = keyOf(index);
    if (!key || index + delta < 1 || index + delta >= count()) return;
    let moved = key;
    if (await edit(() => options.transfers.editPages(draft => { moved = moveHomePage(draft, key, delta); }))) show(moved);
  }
  async function moveCards(slots: readonly number[], targetIndex: number): Promise<void> {
    if (targetIndex < 0 || targetIndex >= count() || targetIndex === currentIndex() || !homeView()) return;
    // Every card must still be on the page the editor shows.
    const shown = state.editingSubpage ? options.codec.getSubpage(state.editingSubpage).grid : state.grid;
    if (!slots.every(slot => shown.includes(slot))) return;
    const target = keyOf(targetIndex) ?? 0;
    if (await edit(() => options.transfers.moveToPage(slots, target)))
      options.shell.showBanner(`Moved to page ${targetIndex + 1}.`, "success");
  }

  function button(className: string, text: string, label: string, handler: () => void, disabled = false): HTMLButtonElement {
    const element = document.createElement("button");
    element.type = "button";
    element.className = className;
    element.textContent = text;
    element.title = label;
    element.setAttribute("aria-label", label);
    element.disabled = disabled;
    element.addEventListener("click", event => { event.preventDefault(); handler(); });
    return element;
  }

  function renderBar(): void {
    const wrap = els.previewWrap as HTMLElement | undefined;
    if (!wrap?.parentNode) return;
    let bar = els.homePageBar as HTMLElement | undefined;
    if (!bar) {
      bar = document.createElement("div");
      bar.className = "sp-home-pages";
      wrap.parentNode.insertBefore(bar, wrap);
      els.homePageBar = bar;
    }
    bar.innerHTML = "";
    const canEdit = editable();
    if (count() < 2 && !canEdit) { bar.classList.add("sp-hidden"); return; }
    bar.classList.remove("sp-hidden");
    const current = currentIndex();
    const tabs = document.createElement("div");
    tabs.className = "sp-home-page-tabs";
    tabs.setAttribute("role", "tablist");
    tabs.setAttribute("aria-label", "Home pages");
    const label = document.createElement("span");
    label.className = "sp-home-page-label";
    label.textContent = "Pages";
    tabs.appendChild(label);
    for (let index = 0; index < count(); ++index) {
      const tab = button("sp-home-page-tab" + (index === current ? " active" : ""), String(index + 1),
        `Show page ${index + 1}`, () => select(index));
      tab.setAttribute("role", "tab");
      tab.setAttribute("aria-selected", index === current ? "true" : "false");
      tabs.appendChild(tab);
    }
    if (canEdit && count() < MAX_HOME_PAGES)
      tabs.appendChild(button("sp-home-page-tab sp-home-page-add", "+", "Add a page", () => void add(), busy));
    bar.appendChild(tabs);
    if (canEdit && current > 0) {
      const actions = document.createElement("div");
      actions.className = "sp-home-page-actions";
      actions.appendChild(button("sp-home-page-action", "← Move left", `Move page ${current + 1} to the left`,
        () => void move(current, -1), busy || current <= 1));
      actions.appendChild(button("sp-home-page-action", "Move right →", `Move page ${current + 1} to the right`,
        () => void move(current, 1), busy || current >= count() - 1));
      actions.appendChild(button("sp-home-page-action sp-home-page-delete", "Delete page", `Delete page ${current + 1}`,
        () => void remove(current), busy));
      bar.appendChild(actions);
    }
  }

  function renderDots(): void {
    const screen = els.previewScreen as HTMLElement | undefined;
    if (!screen) return;
    let dots = screen.querySelector<HTMLElement>(".sp-home-dots");
    const shown = count() > 1 && homeView();
    screen.classList.toggle("sp-has-home-dots", shown);
    if (!shown) { dots?.remove(); return; }
    if (!dots) {
      dots = document.createElement("div");
      dots.className = "sp-home-dots";
      dots.setAttribute("aria-hidden", "true");
      screen.appendChild(dots);
    }
    dots.innerHTML = "";
    dots.style.setProperty("--sp-home-dot-count", String(count()));
    dots.title = "Page dots: on the panel a tap on a dot shows that page";
    const current = currentIndex();
    for (let index = 0; index < count(); ++index) {
      const dot = document.createElement("span");
      dot.className = "sp-home-dot" + (index === current ? " active" : "");
      dots.appendChild(dot);
    }
  }

  function render(): void {
    renderBar();
    renderDots();
  }

  return { editable, count, currentIndex, homeView, select, add, remove, move, moveCards, render };
}
