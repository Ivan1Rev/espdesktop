// Fork add-on (phase P4E-finish): a static picture of the pop-up ("sheet") the
// panel opens when a card is tapped, drawn over the editor's screen preview
// while such a card is selected. It only shows; nothing here saves anything.
//
// Cards with a pop-up: the Spotify widget (widget_kind=now_playing) and an app
// card whose "Pop-up on the panel" is the Spotify player (app_sheet=now_playing)
// show the player; the Timer widget shows the timer sheet.
//
// Sizes follow the panel's sheets (480 x 480 px, see
// components/espdesktop/sheets/now_playing_sheet.cpp and timer_sheet.cpp),
// written in container units so the picture scales with the preview.

import { configOptionValue } from "../model/config_primitives";
import { widgetKind } from "./config_widget_options";

export type SheetPreviewKind = "now_playing" | "timer";

export interface SheetPreviewState {
    readonly page: number | null;
    readonly slot: number;
    readonly kind: SheetPreviewKind;
}

// The sheet a tap on this card opens on the panel, if the editor can picture it.
export function sheetPreviewKindForCard(card: {
    readonly type?: string | null; readonly options?: string | null; readonly sensor?: string | null;
} | null | undefined): SheetPreviewKind | null {
    if (!card) return null;
    if (card.type === "widget") {
        const kind = widgetKind(card.options).value;
        return kind === "now_playing" || kind === "timer" ? kind : null;
    }
    if (card.type === "companion" && !card.sensor &&
        configOptionValue(card.options, "app_sheet") === "now_playing") return "now_playing";
    return null;
}

export interface SheetPreviewActions {
    readonly back: () => void;
    // Only for app cards that also own a shortcut page.
    readonly editShortcutPage?: (() => void) | undefined;
}

// Panel pixels (480 wide) in container units of the 480 px sheet.
function u(px: number): string {
    return (px / 4.8).toFixed(3) + "cqw";
}

// Material Design Icons paths (Apache 2.0), drawn inline so the editor's icon
// font needs no new glyphs.
const PATHS: Readonly<Record<string, string>> = {
    backPath: "M15.41,16.58L10.83,12L15.41,7.41L14,6L8,12L14,18L15.41,16.58Z",
    downPath: "M7.41,8.58L12,13.17L16.59,8.58L18,10L12,16L6,10L7.41,8.58Z",
    queuePath: "M19,9H2V11H19V9M19,5H2V7H19V5M2,15H15V13H2V15M17,13V19L22,16L17,13Z",
    lyricsPath: "M15,6H3V8H15V6M15,10H3V12H15V10M3,16H11V14H3V16M17,6V14.18C16.69,14.07 16.35,14 16,14A3,3 0 0,0 " +
        "13,17A3,3 0 0,0 16,20A3,3 0 0,0 19,17V8H22V6H17Z",
    previousPath: "M6,18V6H8V18H6M9.5,12L18,6V18L9.5,12Z",
    playPath: "M8,5.14V19.14L19,12.14L8,5.14Z",
    nextPath: "M16,18H18V6H16M6,18L14.5,12L6,6V18Z",
    heartPath: "M12.1,18.55L12,18.65L11.89,18.55C7.14,14.24 4,11.39 4,8.5C4,6.5 5.5,5 7.5,5C9.04,5 10.54,6 " +
        "11.07,7.36H12.93C13.46,6 14.96,5 16.5,5C18.5,5 20,6.5 20,8.5C20,11.39 16.86,14.24 12.1,18.55M16.5," +
        "3C14.76,3 13.09,3.81 12,5.08C10.91,3.81 9.24,3 7.5,3C4.42,3 2,5.41 2,8.5C2,12.27 5.4,15.36 10.55," +
        "20.03L12,21.35L13.45,20.03C18.6,15.36 22,12.27 22,8.5C22,5.41 19.58,3 16.5,3Z",
    musicPath: "M21,3V15.5A3.5,3.5 0 0,1 17.5,19A3.5,3.5 0 0,1 14,15.5A3.5,3.5 0 0,1 17.5,12C18.04,12 18.55," +
        "12.12 19,12.34V6.47L9,8.6V17.5A3.5,3.5 0 0,1 5.5,21A3.5,3.5 0 0,1 2,17.5A3.5,3.5 0 0,1 5.5,14C6.04," +
        "14 6.55,14.12 7,14.34V6L21,3Z",
    minusPath: "M19,13H5V11H19V13Z",
    plusPath: "M19,13H13V19H11V13H5V11H11V5H13V11H19V13Z",
};

function svg(name: string, side: number, colour = "currentColor"): string {
    return '<svg viewBox="0 0 24 24" aria-hidden="true" style="width:' + u(side) + ";height:" + u(side) +
        ';display:block"><path fill="' + colour + '" d="' + PATHS[name] + '"/></svg>';
}

const STYLE_ID = "sp-sheet-preview-style";
const STYLES =
    ".sp-sheet-preview{position:absolute;inset:0;z-index:30;container-type:inline-size;overflow:hidden;" +
    "border-radius:inherit;color:#fff;font-family:Roboto,system-ui,sans-serif;cursor:default;user-select:none}" +
    ".sp-sheet-preview *{box-sizing:border-box}" +
    ".sp-sheet-preview .sp-sp-abs{position:absolute}" +
    ".sp-sheet-preview .sp-sp-round{position:absolute;display:flex;align-items:center;justify-content:center;" +
    "border-radius:50%;background:rgba(255,255,255,.16);border:1px solid rgba(255,255,255,.26);color:#fff;padding:0}" +
    ".sp-sheet-preview button.sp-sp-round{cursor:pointer;font:inherit}" +
    ".sp-sheet-preview button.sp-sp-round:hover{background:rgba(255,255,255,.3)}" +
    ".sp-sheet-preview button.sp-sp-round:focus-visible,.sp-sheet-preview .sp-sp-link:focus-visible" +
    "{outline:2px solid #6aa9ff;outline-offset:2px}" +
    ".sp-sheet-preview .sp-sp-note{position:absolute;left:" + u(40) + ";right:" + u(40) + ";padding:" + u(10) + " " +
    u(14) + ";border-radius:" + u(16) + ";background:rgba(10,10,14,.78);border:1px solid rgba(255,255,255,.22);" +
    "text-align:center;font-size:" + u(15) + ";line-height:1.35}" +
    ".sp-sheet-preview .sp-sp-links{display:flex;justify-content:center;gap:" + u(16) + ";margin-top:" + u(6) + "}" +
    ".sp-sheet-preview .sp-sp-link{background:none;border:0;padding:0;font:inherit;color:#8ab8ff;cursor:pointer;" +
    "text-decoration:underline}" +
    ".sp-sheet-preview .sp-sp-text{position:absolute;left:" + u(30) + ";right:" + u(30) + ";text-align:center;" +
    "white-space:nowrap;overflow:hidden;text-overflow:ellipsis}";

function ensureStyles(document: Document): void {
    if (document.getElementById(STYLE_ID)) return;
    const style = document.createElement("style");
    style.id = STYLE_ID;
    style.textContent = STYLES;
    document.head.appendChild(style);
}

function box(x: number, y: number, w: number, h: number): string {
    return "left:" + u(x) + ";top:" + u(y) + ";width:" + u(w) + ";height:" + u(h) + ";";
}

// Round button centred at (cx, cy).
function round(cx: number, cy: number, side: number, icon: string, iconSide: number, extra = ""): string {
    return '<span class="sp-sp-round" style="' + box(cx - side / 2, cy - side / 2, side, side) + extra + '">' +
        svg(icon, iconSide) + "</span>";
}

function playerHtml(): string {
    // Cover: the whole screen. The editor has no song, so a neutral picture
    // with a note stands in for the album cover.
    let html = '<span class="sp-sp-abs" style="inset:0;background:radial-gradient(circle at 50% 32%,#4a4f5c 0,' +
        '#2b2e36 45%,#16171c 100%)"></span>' +
        '<span class="sp-sp-abs" style="' + box(190, 62, 100, 100) + 'opacity:.35;color:#fff">' + svg("musicPath", 100) +
        "</span>";
    // Frosted banner x 12, y 260, 456 x 208, radius 28.
    html += '<span class="sp-sp-abs" style="' + box(12, 260, 456, 208) + "border-radius:" + u(28) +
        ";background:rgba(255,255,255,.14);border:1px solid rgba(255,255,255,.24);" +
        'backdrop-filter:blur(14px);-webkit-backdrop-filter:blur(14px)"></span>';
    html += '<span class="sp-sp-text" style="top:' + u(276) + ";font-size:" + u(22) + ';line-height:1.25">Song title</span>';
    html += '<span class="sp-sp-text" style="top:' + u(304) + ";font-size:" + u(17) + ';line-height:1.25;' +
        'color:rgba(255,255,255,.7)">Artist · Album</span>';
    // Seek bar x 33..447, y 338..343, knob 18 px; times under it.
    html += '<span class="sp-sp-abs" style="' + box(33, 338, 414, 5) + "border-radius:" + u(3) +
        ';background:rgba(255,255,255,.3)"></span>';
    html += '<span class="sp-sp-abs" style="' + box(33, 338, 120, 5) + "border-radius:" + u(3) +
        ';background:#fff"></span>';
    html += '<span class="sp-sp-abs" style="' + box(144, 331, 18, 18) + 'border-radius:50%;background:#fff"></span>';
    html += '<span class="sp-sp-abs" style="left:' + u(33) + ";top:" + u(352) + ";font-size:" + u(15) +
        ';color:rgba(255,255,255,.7)">1:02</span>';
    html += '<span class="sp-sp-abs" style="right:' + u(33) + ";top:" + u(352) + ";font-size:" + u(15) +
        ';color:rgba(255,255,255,.7)">3:34</span>';
    // Controls, centre y 404.
    html += round(61, 404, 44, "lyricsPath", 22);
    html += round(145, 404, 52, "previousPath", 28);
    html += '<span class="sp-sp-round" style="' + box(240 - 33, 404 - 33, 66, 66) +
        'background:#fff;border-color:#fff;color:#111">' + svg("playPath", 34) + "</span>";
    html += round(335, 404, 52, "nextPath", 28);
    html += round(419, 404, 44, "heartPath", 22);
    // Up next, top right (the close button is the real back button).
    html += round(444, 34, 44, "queuePath", 22);
    return html;
}

function timerHtml(): string {
    let html = '<span class="sp-sp-abs" style="inset:0;background:linear-gradient(#16204a,#0f0f18)"></span>';
    // Chips Timer | Stopwatch in the top row.
    html += '<span class="sp-sp-abs" style="' + box(141, 16, 76, 36) + "border-radius:" + u(18) +
        ";background:#fff;color:#111;font-size:" + u(18) + ';display:flex;align-items:center;justify-content:center">' +
        "Timer</span>";
    html += '<span class="sp-sp-abs" style="' + box(224, 16, 114, 36) + "border-radius:" + u(18) +
        ";background:rgba(255,255,255,.12);border:1px solid rgba(255,255,255,.22);font-size:" + u(18) +
        ';display:flex;align-items:center;justify-content:center">Stopwatch</span>';
    html += '<span class="sp-sp-text" style="top:' + u(96) + ";font-size:" + u(112) + ";font-weight:300;" +
        'line-height:1">05:00</span>';
    // - [1 min] [5 min] [10 min] [25 min] +
    html += round(45, 315, 44, "minusPath", 22);
    html += round(435, 315, 44, "plusPath", 22);
    const presets: Array<[string, number, number, boolean]> = [
        ["1 min", 77, 72, false], ["5 min", 155, 72, true], ["10 min", 233, 82, false], ["25 min", 321, 82, false]];
    for (const [label, x, w, active] of presets) {
        html += '<span class="sp-sp-abs" style="' + box(x, 297, w, 36) + "border-radius:" + u(18) + ";font-size:" +
            u(17) + ";display:flex;align-items:center;justify-content:center;" + (active
            ? "background:#fff;color:#111" : "background:rgba(255,255,255,.12);border:1px solid rgba(255,255,255,.22)") +
            '">' + label + "</span>";
    }
    html += '<span class="sp-sp-abs" style="' + box(20, 396, 216, 60) + "border-radius:" + u(30) +
        ";background:rgba(255,255,255,.06);border:1px solid rgba(255,255,255,.12);color:rgba(255,255,255,.4);" +
        "font-size:" + u(22) + ';display:flex;align-items:center;justify-content:center">Reset</span>';
    html += '<span class="sp-sp-abs" style="' + box(244, 396, 216, 60) + "border-radius:" + u(30) +
        ";background:#fff;color:#111;font-size:" + u(22) +
        ';display:flex;align-items:center;justify-content:center">Start</span>';
    return html;
}

// Builds the picture for `kind`. The caller places it in the screen preview
// (position: relative) and removes it when the card is no longer selected.
export function renderSheetPreview(document: Document, kind: SheetPreviewKind,
                                   actions: SheetPreviewActions): HTMLElement {
    ensureStyles(document);
    const overlay = document.createElement("div");
    overlay.className = "sp-sheet-preview";
    overlay.setAttribute("role", "group");
    overlay.setAttribute("aria-label", kind === "timer" ? "Timer pop-up preview" : "Spotify player pop-up preview");
    overlay.innerHTML = kind === "timer" ? timerHtml() : playerHtml();

    // The sheet's own close button (top left) is the way back, as on the panel.
    const close = document.createElement("button");
    close.type = "button";
    close.className = "sp-sp-round";
    close.setAttribute("aria-label", "Back to the layout");
    close.title = "Back to the layout";
    close.setAttribute("style", box(14, 12, 44, 44));
    close.innerHTML = svg(kind === "timer" ? "downPath" : "backPath", 26);
    close.addEventListener("click", (event) => {
        event.stopPropagation();
        actions.back();
    });
    overlay.appendChild(close);

    const note = document.createElement("div");
    note.className = "sp-sp-note";
    note.style.top = u(kind === "timer" ? 214 : 176);
    const text = document.createElement("div");
    text.textContent = kind === "timer"
        ? "Tapping this card on the panel opens this timer."
        : "Tapping this card on the panel opens this player.";
    note.appendChild(text);
    const links = document.createElement("div");
    links.className = "sp-sp-links";
    const backLink = document.createElement("button");
    backLink.type = "button";
    backLink.className = "sp-sp-link";
    backLink.textContent = "Back to the layout";
    backLink.addEventListener("click", (event) => {
        event.stopPropagation();
        actions.back();
    });
    links.appendChild(backLink);
    if (actions.editShortcutPage) {
        const edit = document.createElement("button");
        edit.type = "button";
        edit.className = "sp-sp-link";
        edit.textContent = "Edit the shortcut page";
        edit.addEventListener("click", (event) => {
            event.stopPropagation();
            actions.editShortcutPage!();
        });
        links.appendChild(edit);
    }
    note.appendChild(links);
    overlay.appendChild(note);
    // Clicks inside the picture never reach the grid underneath.
    for (const type of ["click", "pointerdown", "mousedown", "dblclick", "contextmenu", "dragstart"]) {
        overlay.addEventListener(type, (event) => event.stopPropagation());
    }
    return overlay;
}
