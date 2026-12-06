// Saved layouts (fork add-on, phase P9): the "Layouts" card on the System
// page. Shown only when the panel advertises `layouts` in
// /api/v1/capabilities. Talks to /api/v1/layouts (see
// components/espdesktop/layouts.h); every change goes through the editor's
// reset session, which adds the X-EspDesktop-Epoch header like every other
// configuration write.

import { resetSession } from "../api/reset_session";

export interface LayoutSummary {
    slot: number;
    name: string;
    bytes: number;
    cards: number;
    pages: number;
    active: boolean;
    modified: boolean;
    cells: string[];
}

export interface LayoutsListing {
    available: boolean;
    slots: number;
    capacity_bytes: number;
    free_bytes: number;
    largest_free_bytes: number;
    active: number;
    last: number;
    modified: boolean;
    current_saved: boolean;
    keep_name: string;
    layouts: LayoutSummary[];
}

export const LAYOUT_SLOTS = 8;
export const LAYOUT_NAME_MAX = 24;
const NAME_PATTERN = /^[A-Za-z0-9\-_.,()'!&:# ]{1,24}$/;
export const LAYOUT_FILE_EXTENSION = ".espdesktop-layout";

// The same rule as the firmware (layout_store.h valid_name).
export function validLayoutName(name: string): boolean {
    return NAME_PATTERN.test(name) && !name.startsWith(" ") && !name.endsWith(" ");
}

// Card kind letters of the thumbnails (layout_store.h CellKind).
export const LAYOUT_CELL_COLOURS: Readonly<Record<string, string>> = {
    a: "#6aa9ff",  // app
    s: "#b98cff",  // shortcut
    w: "#5fd6a3",  // widget
    f: "#ffb340",  // folder
    o: "#e8956b",  // other
    ".": "#888888", // empty
};

export function parseLayoutsListing(value: unknown): LayoutsListing | null {
    if (!value || typeof value !== "object" || Array.isArray(value)) return null;
    const v = value as Record<string, unknown>;
    if (typeof v.available !== "boolean" || !Array.isArray(v.layouts)) return null;
    const layouts: LayoutSummary[] = [];
    for (const item of v.layouts) {
        if (!item || typeof item !== "object") return null;
        const l = item as Record<string, unknown>;
        if (!Number.isInteger(l.slot) || typeof l.name !== "string") return null;
        layouts.push({
            slot: l.slot as number,
            name: l.name,
            bytes: Number(l.bytes) || 0,
            cards: Number(l.cards) || 0,
            pages: Number(l.pages) || 1,
            active: l.active === true,
            modified: l.modified === true,
            cells: Array.isArray(l.cells) ? l.cells.filter((c): c is string => typeof c === "string") : [],
        });
    }
    return {
        available: v.available,
        slots: Number(v.slots) || LAYOUT_SLOTS,
        capacity_bytes: Number(v.capacity_bytes) || 0,
        free_bytes: Number(v.free_bytes) || 0,
        largest_free_bytes: Number(v.largest_free_bytes) || 0,
        active: Number(v.active) || 0,
        last: Number(v.last) || 0,
        modified: v.modified === true,
        current_saved: v.current_saved === true,
        keep_name: typeof v.keep_name === "string" ? v.keep_name : "",
        layouts,
    };
}

// The first slot without a layout, 0 when all are used.
export function firstFreeLayoutSlot(listing: LayoutsListing): number {
    const used = new Set(listing.layouts.map(l => l.slot));
    for (let slot = 1; slot <= (listing.slots || LAYOUT_SLOTS); ++slot) if (!used.has(slot)) return slot;
    return 0;
}

// A name that is not taken yet ("Layout 3").
export function suggestLayoutName(listing: LayoutsListing): string {
    const names = new Set(listing.layouts.map(l => l.name));
    for (let n = listing.layouts.length + 1; n < 100; ++n) {
        const name = "Layout " + n;
        if (!names.has(name)) return name;
    }
    return "Layout";
}

export function layoutFileName(name: string): string {
    return name.replace(/[^A-Za-z0-9_-]/g, "-") + LAYOUT_FILE_EXTENSION;
}

type Fetch = (input: string, init?: RequestInit) => Promise<Response>;

async function errorText(response: Response): Promise<string> {
    const body = await response.json().catch(() => null) as { error?: string } | null;
    return body?.error || ("The panel answered " + response.status);
}

export class LayoutsApi {
    constructor(private readonly get: Fetch, private readonly write: Fetch) {}

    async supported(): Promise<boolean> {
        const response = await this.get("/api/v1/capabilities", { cache: "no-store" });
        if (!response.ok) return false;
        const value = await response.json().catch(() => null) as { layouts?: { path?: string } } | null;
        return value?.layouts?.path === "/api/v1/layouts";
    }
    async list(): Promise<LayoutsListing> {
        const response = await this.get("/api/v1/layouts", { cache: "no-store" });
        if (!response.ok) throw new Error(await errorText(response));
        const listing = parseLayoutsListing(await response.json().catch(() => null));
        if (!listing) throw new Error("The panel sent an unreadable list of layouts");
        return listing;
    }
    private async send(path: string, method: string, body?: BodyInit, type = "application/x-www-form-urlencoded") {
        const response = await this.write(path, {
            method, body: body ?? "", headers: { "Content-Type": type }, credentials: "include",
        });
        if (!response.ok) throw new Error(await errorText(response));
        return response.json().catch(() => ({}));
    }
    saveCurrent(slot: number, name: string) {
        return this.send(`/api/v1/layouts/${slot}?name=${encodeURIComponent(name)}`, "PUT");
    }
    rename(slot: number, name: string) {
        return this.send(`/api/v1/layouts/${slot}?rename=1&name=${encodeURIComponent(name)}`, "PUT");
    }
    upload(slot: number, name: string, bytes: Uint8Array) {
        return this.send(`/api/v1/layouts/${slot}?import=1&name=${encodeURIComponent(name)}`, "PUT",
            bytes as unknown as BodyInit, "application/vnd.espdesktop.panel-config");
    }
    apply(slot: number) {
        return this.send(`/api/v1/layouts/${slot}/apply`, "POST") as Promise<{ applied?: number; kept?: string }>;
    }
    remove(slot: number) {
        return this.send(`/api/v1/layouts/${slot}/delete`, "POST");
    }
    async download(slot: number): Promise<Blob> {
        const response = await this.get(`/api/v1/layouts/${slot}`, { cache: "no-store" });
        if (!response.ok) throw new Error(await errorText(response));
        return response.blob();
    }
}

function thumbnail(cells: string): HTMLElement {
    const grid = document.createElement("div");
    grid.className = "sp-layout-thumb";
    for (let i = 0; i < 9; ++i) {
        const cell = document.createElement("i");
        const kind = cells[i] || ".";
        cell.style.background = LAYOUT_CELL_COLOURS[kind] || LAYOUT_CELL_COLOURS["."]!;
        if (kind === ".") cell.style.opacity = ".45";
        grid.appendChild(cell);
    }
    return grid;
}

function button(label: string, onClick: () => void, extra = ""): HTMLButtonElement {
    const b = document.createElement("button");
    b.type = "button";
    b.className = "sp-action-btn sp-layout-btn" + (extra ? " " + extra : "");
    b.textContent = label;
    b.addEventListener("click", onClick);
    return b;
}

export function buildLayoutsCard(
    makeCard: (title: string, body: HTMLElement, collapsed: boolean) => HTMLElement,
    infoPanel: (id: string, text: string) => HTMLElement,
    api: LayoutsApi = new LayoutsApi(
        (input, init) => globalThis.fetch(input, init),
        (input, init) => resetSession().fetch(input, init)),
): HTMLElement {
    const body = document.createElement("div");
    body.className = "sp-layouts";
    body.appendChild(infoPanel("sp-layouts-info",
        "A layout is the cards, pages and folders of the panel: never its settings (Wi-Fi, time zone, " +
        "brightness, top bar and the rest stay as they are when you switch). The panel keeps up to 8 layouts. " +
        "Switching to another layout first keeps the current one as \"Main\" when it is not saved yet. " +
        "The full backup above still saves everything at once."));
    const status = document.createElement("p");
    status.className = "sp-layouts-status";
    status.setAttribute("role", "status");
    const list = document.createElement("div");
    list.className = "sp-layouts-list";
    const actions = document.createElement("div");
    actions.className = "sp-btn-row sp-layouts-actions";
    const nameInput = document.createElement("input");
    nameInput.className = "sp-input sp-layouts-name";
    nameInput.type = "text";
    nameInput.maxLength = LAYOUT_NAME_MAX;
    nameInput.placeholder = "Name";
    nameInput.setAttribute("aria-label", "Name of the new layout");
    const fileInput = document.createElement("input");
    fileInput.type = "file";
    fileInput.accept = LAYOUT_FILE_EXTENSION + ",application/octet-stream";
    fileInput.hidden = true;
    body.append(status, list, actions, fileInput);
    const card = makeCard("Layouts", body, true);
    card.classList.add("sp-hidden");

    let listing: LayoutsListing | null = null;
    let busy = false;
    const say = (text: string, error = false) => {
        status.textContent = text;
        status.classList.toggle("sp-layouts-error", error);
    };
    const run = async (work: () => Promise<unknown>, done: string) => {
        if (busy) return;
        busy = true;
        say("Working…");
        try {
            await work();
            say(done);
        } catch (error) {
            say((error as Error).message || String(error), true);
        } finally {
            busy = false;
            await refresh(false);
        }
    };

    const render = () => {
        list.replaceChildren();
        actions.replaceChildren();
        if (!listing) return;
        if (!listing.available) {
            say("Layout storage is not available on this panel.", true);
            return;
        }
        for (const layout of listing.layouts) {
            const row = document.createElement("div");
            row.className = "sp-layout-row" + (layout.active ? " sp-layout-active" : "");
            row.appendChild(thumbnail(layout.cells[0] || ""));
            const text = document.createElement("div");
            text.className = "sp-layout-text";
            const name = document.createElement("strong");
            name.textContent = layout.name;
            const detail = document.createElement("span");
            detail.textContent = (layout.active ? "Active · " : layout.modified ? "Active, changed since saved · " : "") +
                layout.cards + (layout.cards === 1 ? " card" : " cards") + " · " +
                layout.pages + (layout.pages === 1 ? " page" : " pages");
            text.append(name, detail);
            const buttons = document.createElement("div");
            buttons.className = "sp-layout-buttons";
            buttons.append(
                button(layout.active ? "Showing" : "Switch to", () => {
                    if (layout.active) return;
                    const keep = listing && !listing.current_saved && listing.keep_name
                        ? `\n\nThe layout on the panel now is not saved: it is kept as "${listing.keep_name}" first.` : "";
                    if (!confirm(`Switch the panel to "${layout.name}"? Cards and pages change; settings stay.${keep}`)) return;
                    void run(async () => {
                        const result = await api.apply(layout.slot);
                        say(result.kept ? `Switched. Your previous layout was kept as "${result.kept}".` : "Switched.");
                        // The editor shows the old cards until it loads the new document.
                        setTimeout(() => window.location.reload(), 1500);
                    }, "Switched to " + layout.name + ". Reloading the editor…");
                }, layout.active ? "sp-layout-current" : "sp-layout-primary"),
                button("Save here", () => {
                    if (!confirm(`Replace "${layout.name}" with the layout the panel shows now?`)) return;
                    void run(() => api.saveCurrent(layout.slot, layout.name), `Saved the panel's layout as "${layout.name}".`);
                }),
                button("Rename", () => {
                    const next = (prompt("New name (1 to 24 letters, digits, spaces):", layout.name) || "").trim();
                    if (!next || next === layout.name) return;
                    if (!validLayoutName(next)) { say("Use 1 to 24 letters, digits, spaces or - _ . , ( ) ' ! & : #", true); return; }
                    void run(() => api.rename(layout.slot, next), `Renamed to "${next}".`);
                }),
                button("Download", () => {
                    void run(async () => {
                        const blob = await api.download(layout.slot);
                        const link = document.createElement("a");
                        link.href = URL.createObjectURL(blob);
                        link.download = layoutFileName(layout.name);
                        document.body.appendChild(link);
                        link.click();
                        link.remove();
                        setTimeout(() => URL.revokeObjectURL(link.href), 5000);
                    }, `Downloaded "${layout.name}".`);
                }),
                button("Delete", () => {
                    if (!confirm(`Delete the layout "${layout.name}" from the panel? What the panel shows now does not change.`)) return;
                    void run(() => api.remove(layout.slot), `Deleted "${layout.name}".`);
                }, "sp-layout-danger"),
            );
            row.append(text, buttons);
            list.appendChild(row);
        }
        if (!listing.layouts.length) {
            const empty = document.createElement("p");
            empty.className = "sp-layouts-empty";
            empty.textContent = "No saved layouts yet.";
            list.appendChild(empty);
        }
        const free = firstFreeLayoutSlot(listing);
        nameInput.value = nameInput.value || suggestLayoutName(listing);
        const saveButton = button("Save current layout as…", () => {
            const name = nameInput.value.trim();
            if (!validLayoutName(name)) { say("Use 1 to 24 letters, digits, spaces or - _ . , ( ) ' ! & : #", true); return; }
            const existing = listing?.layouts.find(l => l.name === name);
            if (existing && !confirm(`Replace "${name}" with the layout the panel shows now?`)) return;
            const slot = existing ? existing.slot : free;
            if (!slot) { say("All 8 layouts are in use: delete one first.", true); return; }
            nameInput.value = "";
            void run(() => api.saveCurrent(slot, name), `Saved the panel's layout as "${name}". Unsaved edits in this editor are not included: save them first.`);
        }, "sp-layout-primary");
        const uploadButton = button("Upload a layout file…", () => fileInput.click());
        actions.append(nameInput, saveButton, uploadButton);
        if (!free) saveButton.title = "All 8 layouts are in use";
        const used = listing.layouts.length;
        if (!status.textContent || status.dataset.auto === "1") {
            say(`${used} of ${listing.slots} saved on the panel` +
                (listing.capacity_bytes ? ` \u00b7 ${Math.round(listing.free_bytes / 1024)} of ${Math.round(listing.capacity_bytes / 1024)} KB free` : "") + ".");
            status.dataset.auto = "1";
        }
    };

    fileInput.addEventListener("change", () => {
        const file = fileInput.files?.[0];
        fileInput.value = "";
        if (!file || !listing) return;
        const base = file.name.replace(/\.[^.]*$/, "").replace(/[^A-Za-z0-9\-_.,()'!&:# ]/g, " ").trim().slice(0, LAYOUT_NAME_MAX).trim();
        const name = (prompt("Name for the uploaded layout:", validLayoutName(base) ? base : suggestLayoutName(listing)) || "").trim();
        if (!name) return;
        if (!validLayoutName(name)) { say("Use 1 to 24 letters, digits, spaces or - _ . , ( ) ' ! & : #", true); return; }
        const existing = listing.layouts.find(l => l.name === name);
        if (existing && !confirm(`Replace "${name}" with the uploaded file?`)) return;
        const slot = existing ? existing.slot : firstFreeLayoutSlot(listing);
        if (!slot) { say("All 8 layouts are in use: delete one first.", true); return; }
        void run(async () => api.upload(slot, name, new Uint8Array(await file.arrayBuffer())),
            `Uploaded "${name}". Switch to it to see it on the panel.`);
    });

    const refresh = async (auto = true) => {
        try {
            listing = await api.list();
            if (auto) status.dataset.auto = "1";
            else delete status.dataset.auto;
            render();
        } catch (error) {
            say((error as Error).message || String(error), true);
        }
    };

    void api.supported().then(supported => {
        if (!supported) return;
        card.classList.remove("sp-hidden");
        void refresh();
    }).catch(() => undefined);
    return card;
}
