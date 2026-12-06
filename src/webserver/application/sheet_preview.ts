// Fork add-on (phase P4E-finish): a static picture of the pop-up ("sheet") the
// panel opens when a card is tapped, drawn over the editor's screen preview
// while such a card is selected. It only shows; nothing here saves anything.
//
// Cards with a pop-up: the Spotify widget (widget_kind=now_playing) and an app
// card whose "Pop-up on the panel" is the Spotify player (app_sheet=now_playing)
// show the player; the Timer widget shows the timer sheet; the Settings widget
// (phase P8) shows the settings sheet with sample values; the performance,
// clock / analog clock / date and weather widgets (phase N15) show "This PC",
// the calendar and the forecast.
//
// Sizes follow the panel's sheets (480 x 480 px, see
// components/espdesktop/sheets/now_playing_sheet.cpp and timer_sheet.cpp),
// written in container units so the picture scales with the preview.

import { configOptionValue } from "../model/config_primitives";
import { widgetKind } from "./config_widget_options";

export type SheetPreviewKind = "now_playing" | "timer" | "settings" | "app" | "claude_usage" | "trading" |
    "performance" | "calendar" | "weather";

// Widget kinds whose tap opens a sheet the editor can picture (phase N15 added
// performance, the calendar of the clock / analog clock / date widgets, and
// the weather forecast).
const WIDGET_SHEET_PREVIEWS: Readonly<Record<string, SheetPreviewKind>> = {
    now_playing: "now_playing",
    timer: "timer",
    settings: "settings",
    performance: "performance",
    clock: "calendar",
    clock_analog: "calendar",
    date: "calendar",
    weather: "weather",
};

// What the app pop-up preview shows for this card (the panel builds the same
// from the card and its shortcut page).
export interface SheetPreviewContext {
    readonly appName?: string;
    readonly shortcuts?: readonly string[];
}

// The app card pop-ups by option value (app_sheet) and the preview of each.
const APP_SHEET_PREVIEWS: Readonly<Record<string, SheetPreviewKind>> = {
    now_playing: "now_playing",
    default: "app",
    claude_usage: "claude_usage",
    trading: "trading",
};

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
        return kind && Object.prototype.hasOwnProperty.call(WIDGET_SHEET_PREVIEWS, kind)
            ? WIDGET_SHEET_PREVIEWS[kind]! : null;
    }
    if (card.type === "companion" && !card.sensor) {
        const value = configOptionValue(card.options, "app_sheet");
        return value && Object.prototype.hasOwnProperty.call(APP_SHEET_PREVIEWS, value)
            ? APP_SHEET_PREVIEWS[value]! : null;
    }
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
    sunPath: "M3.56,19.08L4.97,20.48L6.75,18.7L5.34,17.3L3.56,19.08ZM12,6Q10.36,6 8.95,6.8Q7.59,7.59 6.8,9Q6,10.36 " +
        "6,12Q6,13.64 6.8,15.05Q7.59,16.41 8.95,17.2Q10.36,18 12,18Q13.64,18 15,17.2Q16.41,16.41 17.2,15.05Q18," +
        "13.64 18,12Q18,10.36 17.2,9Q16.41,7.59 15,6.8Q13.64,6 12,6ZM20.02,12.98L23.02,12.98L23.02,11.02L20.02," +
        "11.02L20.02,12.98ZM17.25,18.7L19.03,20.48L20.44,19.08L18.66,17.3L17.25,18.7ZM20.44,5.02L19.03,3.61L17.25," +
        "5.39L18.66,6.8L20.44,5.02ZM12.98,0.98L11.02,0.98L11.02,3.98L12.98,3.98L12.98,0.98ZM6.75,5.39L4.97,3.61L3.56," +
        "5.02L5.34,6.8L6.75,5.39ZM0.98,12.98L3.98,12.98L3.98,11.02L0.98,11.02L0.98,12.98ZM12.98,20.02L11.02,20.02L11.02," +
        "23.02L12.98,23.02L12.98,20.02Z",
    moonPath: "M2.02,12Q2.02,14.39 3.09,16.55Q4.17,18.66 6.09,20.06Q8.02,21.47 10.36,21.84Q12.7,22.27 15,21.56Q11.86," +
        "20.58 9.94,17.95Q8.02,15.28 8.02,12Q8.02,8.72 9.94,6.09Q11.86,3.42 15,2.44Q12.7,1.73 10.36,2.16Q8.02,2.53 " +
        "6.09,3.94Q4.17,5.34 3.09,7.5Q2.02,9.61 2.02,12Z",
    topBarPath: "M3.98,20.02L20.02,20.02Q20.81,20.02 21.38,19.45Q21.98,18.84 21.98,18L21.98,6Q21.98,5.16 21.38,4.59Q20.81," +
        "3.98 20.02,3.98L3.98,3.98Q3.19,3.98 2.58,4.59Q2.02,5.16 2.02,6L2.02,18Q2.02,18.84 2.58,19.45Q3.19,20.02 3.98," +
        "20.02ZM3.98,11.02L20.02,11.02L20.02,18L3.98,18L3.98,11.02Z",
    forwardPath: "M8.58,16.59L13.17,12L8.58,7.41L9.98,6L15.98,12L9.98,18L8.58,16.59Z",
    refreshPath: "M17.65,6.35C16.2,4.9 14.21,4 12,4A8,8 0 0,0 4,12A8,8 0 0,0 12,20C15.73,20 18.84,17.45 19.73,14H17.65" +
        "C16.83,16.33 14.61,18 12,18A6,6 0 0,1 6,12A6,6 0 0,1 12,6C13.66,6 15.14,6.69 16.22,7.78L13,11H20V4L17.65,6.35Z",
    commandPath: "M6,2A4,4 0 0,1 10,6V8H14V6A4,4 0 0,1 18,2A4,4 0 0,1 22,6A4,4 0 0,1 18,10H16V14H18A4,4 0 0,1 22," +
        "18A4,4 0 0,1 18,22A4,4 0 0,1 14,18V16H10V18A4,4 0 0,1 6,22A4,4 0 0,1 2,18A4,4 0 0,1 6,14H8V10H6A4,4 0 0,1 " +
        "2,6A4,4 0 0,1 6,2M16,18A2,2 0 0,0 18,20A2,2 0 0,0 20,18A2,2 0 0,0 18,16H16V18M14,10H10V14H14V10M6,16A2,2 0 " +
        "0,0 4,18A2,2 0 0,0 6,20A2,2 0 0,0 8,18V16H6M8,6A2,2 0 0,0 6,4A2,2 0 0,0 4,6A2,2 0 0,0 6,8H8V6M18,8A2,2 0 0," +
        "0 20,6A2,2 0 0,0 18,4A2,2 0 0,0 16,6V8H18Z",
    frontPath: "M4,8H8V4H20V16H16V20H4V8M16,8V14H18V6H10V8H16M6,12V18H14V12H6Z",
    closePath: "M19,6.41L17.59,5L12,10.59L6.41,5L5,6.41L10.59,12L5,17.59L6.41,19L12,13.41L17.59,19L19,17.59L13.41,12L19,6.41Z",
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
    // Where the song plays (phase N15), between the two times.
    html += '<span class="sp-sp-text" style="top:' + u(352) + ";font-size:" + u(15) +
        ';color:rgba(255,255,255,.7)">Spotify</span>';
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

// Mock-up 11 with sample values (the panel shows its own).
function settingsHtml(): string {
    let html = '<span class="sp-sp-abs" style="inset:0;background:linear-gradient(#16204a,#0f0f18)"></span>';
    html += '<span class="sp-sp-text" style="top:' + u(23) + ";font-size:" + u(18) + ';line-height:1.25">Settings</span>';
    const card = (y: number, h: number) => '<span class="sp-sp-abs" style="' + box(12, y, 456, h) + "border-radius:" +
        u(24) + ';background:rgba(18,18,24,.4);border:1px solid rgba(255,255,255,.24)"></span>';
    const caps = (y: number, text: string, value: string) =>
        '<span class="sp-sp-abs" style="left:' + u(29) + ";top:" + u(y) + ";font-size:" + u(13) +
        ";letter-spacing:" + u(1) + ';font-weight:600;color:rgba(255,255,255,.62)">' + text + "</span>" +
        '<span class="sp-sp-abs" style="right:' + u(29) + ";top:" + u(y - 2) + ";font-size:" + u(16) +
        ';color:rgba(255,255,255,.68)">' + value + "</span>";
    const slider = (y: number, percent: number, fill: string, icon: string) =>
        '<span class="sp-sp-abs" style="' + box(29, y, 422, 30) + "border-radius:" + u(15) +
        ';background:rgba(255,255,255,.16);overflow:hidden"><span class="sp-sp-abs" style="left:0;top:0;bottom:0;' +
        "width:" + percent + "%;border-radius:" + u(15) + ";background:" + fill + '"></span>' +
        '<span class="sp-sp-abs" style="' + box(9, 5, 20, 20) + 'color:#333">' + svg(icon, 20) + "</span></span>";
    const toggle = (y: number, text: string) =>
        '<span class="sp-sp-abs" style="left:' + u(29) + ";top:" + u(y - 11) + ";font-size:" + u(17) + '">' + text +
        "</span>" + '<span class="sp-sp-abs" style="' + box(401, y - 15, 50, 30) + "border-radius:" + u(15) +
        ';background:#34c759"><span class="sp-sp-abs" style="' + box(23, 3, 24, 24) +
        'border-radius:50%;background:#fff"></span></span>';
    html += card(64, 124) + caps(80, "BRIGHTNESS", "72%") + slider(103, 72, "#fff", "sunPath") +
        toggle(160, "Match my computer screen");
    html += card(197, 124) + caps(213, "WARM LIGHT", "40%") +
        slider(236, 40, "linear-gradient(90deg,#fff,#ffc46b)", "moonPath") + toggle(293, "Follow computer night light");
    html += card(330, 54);
    html += '<span class="sp-sp-abs" style="' + box(28, 345, 24, 24) + '">' + svg("topBarPath", 24) + "</span>";
    html += '<span class="sp-sp-abs" style="left:' + u(62) + ";top:" + u(345) + ";font-size:" + u(17) + '">Top bar</span>';
    html += '<span class="sp-sp-abs" style="right:' + u(56) + ";top:" + u(347) + ";font-size:" + u(14) +
        ';color:rgba(255,255,255,.68)">Weather · Time + seconds · Icons</span>';
    html += '<span class="sp-sp-abs" style="' + box(428, 345, 24, 24) + 'color:rgba(255,255,255,.68)">' +
        svg("forwardPath", 24) + "</span>";
    return html;
}

function escapeHtml(text: string): string {
    return text.replace(/[&<>"']/g, (ch) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[ch]!);
}

// Mock-up 16: the default app pop-up. The panel tints it from the app's icon;
// the editor shows the violet it uses without one.
function appHtml(context: SheetPreviewContext): string {
    const name = (context.appName || "App").trim() || "App";
    let html = '<span class="sp-sp-abs" style="inset:0;background:radial-gradient(circle at 25% 15%,#5b3fc0 0,' +
        'transparent 55%),linear-gradient(170deg,#2a1f55,#0f0f16)"></span>';
    html += '<span class="sp-sp-abs" style="' + box(194, 34, 92, 92) + "border-radius:" + u(22) +
        ";background:rgba(255,255,255,.13);border:1px solid rgba(255,255,255,.24);display:flex;align-items:center;" +
        "justify-content:center;font-size:" + u(44) + ';font-weight:300">' + escapeHtml(name.charAt(0).toUpperCase()) +
        "</span>";
    html += '<span class="sp-sp-text" style="top:' + u(130) + ";font-size:" + u(22) + ';line-height:1.25">' +
        escapeHtml(name) + "</span>";
    html += '<span class="sp-sp-text" style="top:' + u(161) + ";font-size:" + u(16) +
        ';line-height:1.25;color:rgba(255,255,255,.7)"><span style="color:#34d17b">●</span> In front on your computer</span>';
    const tiles: Array<[string, string]> = (context.shortcuts || []).slice(0, 4).map((label) => [label, "commandPath"]);
    tiles.push(["Bring to front", "frontPath"], ["Close window", "closePath"]);
    const count = tiles.length;
    const firstRow = count <= 3 ? count : count === 4 ? 2 : 3;
    const rows = [firstRow, count - firstRow];
    let index = 0;
    for (let row = 0; row < 2; ++row) {
        const n = rows[row]!;
        if (!n) continue;
        const width = n * 146 + (n - 1) * 8;
        const x0 = 12 + (456 - width) / 2;
        for (let i = 0; i < n; ++i, ++index) {
            const [label, icon] = tiles[index]!;
            html += '<span class="sp-sp-abs" style="' + box(x0 + i * 154, 196 + row * 140, 146, 132) +
                "border-radius:" + u(26) + ";background:rgba(18,18,24,.4);border:1px solid rgba(255,255,255,.24);" +
                'display:flex;flex-direction:column;align-items:center;justify-content:center;gap:' + u(10) + '">' +
                svg(icon, 40) + '<span style="font-size:' + u(17) + ';max-width:90%;overflow:hidden;' +
                'text-overflow:ellipsis;white-space:nowrap">' + escapeHtml(label) + "</span></span>";
        }
    }
    return html;
}

function topRow(title: string, subtitle: string): string {
    return '<span class="sp-sp-text" style="top:' + u(14) + ";font-size:" + u(18) + ';line-height:1.2">' + title +
        '</span><span class="sp-sp-text" style="top:' + u(36) + ";font-size:" + u(14) +
        ';line-height:1.2;color:rgba(255,255,255,.7)">' + subtitle + "</span>" +
        round(444, 34, 44, "refreshPath", 24);
}

// Mock-up 07 with sample values.
function claudeHtml(): string {
    let html = '<span class="sp-sp-abs" style="inset:0;background:linear-gradient(#4a2c1c,#15110f)"></span>';
    html += topRow("Claude usage", "updated 14:33");
    const rows: Array<[string, string, string, number, string]> = [
        ["CURRENT SESSION", "5-hour window · resets in 2 h 14 min", "42", 42, "#e8956b"],
        ["THIS WEEK · ALL MODELS", "resets Sunday 09:00", "68", 68, "#e8956b"],
        ["THIS WEEK · FABLE", "Not available", "–", 0, "#e8956b"],
    ];
    rows.forEach(([label, line, value, percent, colour], i) => {
        const y = 68 + i * 134;
        html += '<span class="sp-sp-abs" style="' + box(12, y, 456, 124) + "border-radius:" + u(26) +
            ';background:rgba(18,18,24,.4);border:1px solid rgba(255,255,255,.24)"></span>';
        html += '<span class="sp-sp-abs" style="left:' + u(30) + ";top:" + u(y + 17) + ";font-size:" + u(16) +
            ";letter-spacing:" + u(1) + ';color:rgba(255,255,255,.7)">' + label + "</span>";
        html += '<span class="sp-sp-abs" style="left:' + u(30) + ";top:" + u(y + 42) + ";font-size:" + u(16) +
            ';color:rgba(255,255,255,.7)">' + line + "</span>";
        html += '<span class="sp-sp-abs" style="right:' + u(30) + ";top:" + u(y + 16) + ";font-size:" + u(40) +
            ';font-weight:300;line-height:1">' + value + (percent ? '<span style="font-size:' + u(18) +
            ';color:rgba(255,255,255,.7)">%</span>' : "") + "</span>";
        html += '<span class="sp-sp-abs" style="' + box(30, y + 82, 420, 12) + "border-radius:" + u(6) +
            ';background:rgba(255,255,255,.15);overflow:hidden">' + (percent ? '<span class="sp-sp-abs" style="left:0;' +
            "top:0;bottom:0;width:" + percent + "%;background:" + colour + '"></span>' : "") + "</span>";
    });
    return html;
}

// Mock-up 06 as changed by the owner's note 19: a small two-line header, the
// chart filling the sheet with a price scale on the right and a tag at the
// last price; the timeframe and symbol chips are hidden until the chart is
// tapped on the panel, so the preview shows the chart alone.
function tradingHtml(): string {
    // Sample candles first: the header shows the last close.
    let price = 4187.2;
    const candles: Array<[number, number, number, number]> = [];
    for (let i = 0; i < 34; ++i) {
        const open = price;
        price += Math.sin(i * 1.7) * 3 + (i > 14 ? 1.6 : 0.3);
        candles.push([open, Math.max(open, price) + 2 + (i % 3), Math.min(open, price) - 2 - (i % 2), price]);
    }
    const money = (v: number) => v.toLocaleString("en-US", { minimumFractionDigits: 2, maximumFractionDigits: 2 });
    const last = candles[candles.length - 1]!;
    const change = last[3] - 4187.2;
    let html = '<span class="sp-sp-abs" style="inset:0;background:linear-gradient(#16204a,#0f0f18)"></span>';
    html += '<span class="sp-sp-text" style="top:' + u(10) + ";font-size:" + u(22) + ';line-height:1.2">XAUUSD' +
        '<span style="margin-left:' + u(10) + '">' + money(last[3]) + "</span></span>";
    html += '<span class="sp-sp-text" style="top:' + u(37) + ";font-size:" + u(17) + ';line-height:1.2">' +
        '<span style="color:#34d17b">+' + money(change) + " · +" + (change / 4187.2 * 100).toFixed(2) +
        '%</span><span style="margin-left:' + u(10) + ';color:rgba(255,255,255,.7)">Gold · 1H</span></span>';
    html += round(444, 34, 44, "refreshPath", 24);
    html += '<span class="sp-sp-abs" style="' + box(6, 64, 468, 410) + "border-radius:" + u(20) +
        ';background:rgba(18,18,24,.4);border:1px solid rgba(255,255,255,.24)"></span>';
    // The plot runs from x 16 to the scale at x 402, y 82..456.
    const lo = Math.min(...candles.map((c) => c[2])), hi = Math.max(...candles.map((c) => c[1]));
    const low = lo - (hi - lo) * 0.06, high = hi + (hi - lo) * 0.06;
    const top = 82, height = 374, scaleX = 402;
    const y = (v: number) => top + (high - v) / (high - low) * (height - 1);
    const levels: number[] = [];
    for (let v = Math.ceil(low / 10) * 10; v <= high; v += 10) levels.push(v);
    const lastY = y(last[3]);
    levels.forEach((v) => {
        html += '<span class="sp-sp-abs" style="' + box(7, y(v), scaleX - 8, 1) + 'background:rgba(255,255,255,.08)"></span>';
        if (Math.abs(y(v) - lastY) >= 18) {
            html += '<span class="sp-sp-abs" style="left:' + u(scaleX + 7) + ";top:" + u(y(v) - 8) + ";font-size:" +
                u(13) + ';line-height:1.2;color:rgba(255,255,255,.63)">' + money(v) + "</span>";
        }
    });
    html += '<span class="sp-sp-abs" style="' + box(scaleX - 1, 65, 1, 408) + 'background:rgba(255,255,255,.08)"></span>';
    const pitch = (scaleX - 6 - 16) / 34;
    candles.forEach(([open, hiV, loV, close], i) => {
        const colour = close >= open ? "#34d17b" : "#ff5e57";
        const cx = 16 + pitch * (i + 0.5);
        const bodyTop = y(Math.max(open, close)), bodyBottom = y(Math.min(open, close));
        html += '<span class="sp-sp-abs" style="' + box(cx - 1, y(hiV), 2, y(loV) - y(hiV)) + "background:" +
            colour + '"></span>';
        html += '<span class="sp-sp-abs" style="' + box(cx - 3.5, bodyTop, 7, Math.max(2, bodyBottom - bodyTop)) +
            "border-radius:" + u(1) + ";background:" + colour + '"></span>';
    });
    const tagColour = last[3] >= last[0] ? "#34d17b" : "#ff5e57";
    html += '<span class="sp-sp-abs" style="' + box(7, lastY, scaleX - 8, 0) + "border-top:1px dashed " +
        tagColour + '"></span>';
    html += '<span class="sp-sp-abs" style="' + box(scaleX + 2, lastY - 10, 474 - 6 - scaleX - 2, 20) +
        "border-radius:" + u(4) + ";background:" + tagColour + ";font-size:" + u(13) + ";line-height:" + u(20) +
        ";padding-left:" + u(5) + ';color:#111;box-sizing:border-box">' + money(last[3]) + "</span>";
    return html;
}

// Glass tile of the panel's sheets (dark glass, radius 24).
function glass(x: number, y: number, w: number, h: number, radius = 24, extra = ""): string {
    return '<span class="sp-sp-abs" style="' + box(x, y, w, h) + "border-radius:" + u(radius) +
        ';background:rgba(18,18,24,.4);border:1px solid rgba(255,255,255,.24);' + extra + '"></span>';
}

function textAt(x: number, y: number, size: number, text: string, extra = ""): string {
    return '<span class="sp-sp-abs" style="left:' + u(x) + ";top:" + u(y) + ";font-size:" + u(size) +
        ";line-height:1.2;white-space:nowrap;" + extra + '">' + text + "</span>";
}

function textRight(right: number, y: number, size: number, text: string, extra = ""): string {
    return '<span class="sp-sp-abs" style="right:' + u(right) + ";top:" + u(y) + ";font-size:" + u(size) +
        ";line-height:1.2;white-space:nowrap;" + extra + '">' + text + "</span>";
}

// Filled line graph in a w x h box (values 0..1, oldest first).
function graph(x: number, y: number, w: number, h: number, values: readonly number[], colour: string): string {
    const step = w / (values.length - 1);
    const points = values.map((v, i) => (i * step).toFixed(1) + "," + (h - 2 - v * (h - 4)).toFixed(1));
    return '<svg class="sp-sp-abs" style="' + box(x, y, w, h) + '" viewBox="0 0 ' + w + " " + h +
        '" preserveAspectRatio="none" aria-hidden="true"><polygon fill="' + colour + '" fill-opacity=".28" points="0,' +
        h + " " + points.join(" ") + " " + w + "," + h + '"/><polyline fill="none" stroke="' + colour +
        '" stroke-width="2" points="' + points.join(" ") + '"/></svg>';
}

function wave(count: number, base: number, swing: number, seed: number): number[] {
    const out: number[] = [];
    for (let i = 0; i < count; ++i)
        out.push(Math.max(0.02, Math.min(1, base + Math.sin(i * 0.7 + seed) * swing + Math.sin(i * 1.9 + seed * 2) * swing / 2)));
    return out;
}

// The "This PC" sheet (performance widget) with sample values.
function performanceHtml(): string {
    let html = '<span class="sp-sp-abs" style="inset:0;background:linear-gradient(#16204a,#0f0f18)"></span>';
    html += '<span class="sp-sp-text" style="top:' + u(14) + ";font-size:" + u(18) + ';line-height:1.2">This PC</span>' +
        '<span class="sp-sp-text" style="top:' + u(36) + ";font-size:" + u(15) +
        ';line-height:1.2;color:rgba(255,255,255,.7)">last 60 seconds</span>';
    const tiles: Array<[number, number, string, string, string, string, number[]]> = [
        [12, 66, "CPU", "39%", "Processor · 61°C", "#6aa9ff", wave(30, 0.3, 0.15, 1)],
        [246, 66, "GPU", "6%", "52°C · 2.3 / 12 GB", "#b98cff", wave(30, 0.12, 0.08, 2)],
        [12, 236, "MEMORY", "45%", "13.9 of 31.2 GB", "#5fd6a3", wave(30, 0.42, 0.03, 3)],
        [246, 236, "NETWORK", "13", "KB/s down", "#ffb340", wave(30, 0.15, 0.12, 4)],
    ];
    for (const [x, y, label, value, line, colour, values] of tiles) {
        html += glass(x, y, 222, 160);
        html += textAt(x + 17, y + 24, 17, label, "letter-spacing:" + u(1) + ";color:rgba(255,255,255,.75)");
        html += '<span class="sp-sp-abs" style="right:' + u(480 - x - 222 + 17) + ";top:" + u(y + 10) + ";font-size:" +
            u(36) + ';font-weight:300;line-height:1.2">' + value + "</span>";
        html += textAt(x + 17, y + 52, 16, line, "color:rgba(255,255,255,.75)");
        html += graph(x + 10, y + 76, 202, 76, values, colour);
    }
    html += glass(12, 406, 456, 62);
    html += textAt(28, 424, 17, 'Disk <span style="color:#fff">66%</span>', "color:rgba(255,255,255,.7)");
    html += textAt(130, 424, 17, "↓ 13 KB/s");
    html += textAt(250, 424, 17, "↑ 18 KB/s");
    html += textRight(28, 424, 17, 'Fan <span style="color:#fff">1200</span>', "color:rgba(255,255,255,.7)");
    return html;
}

// The calendar sheet (clock, analog clock and date widgets) for the current month.
function calendarHtml(): string {
    let html = '<span class="sp-sp-abs" style="inset:0;background:linear-gradient(#4a2f1c,#17101a)"></span>';
    const now = new Date();
    const year = now.getFullYear(), month = now.getMonth(), today = now.getDate();
    const title = now.toLocaleString("en-GB", { month: "long" }) + " " + year;
    html += '<span class="sp-sp-text" style="top:' + u(20) + ";font-size:" + u(21) + ';line-height:1.2">' + title + "</span>";
    html += round(394, 34, 44, "backPath", 24) + round(446, 34, 44, "forwardPath", 24);
    html += glass(12, 64, 456, 232);
    const initials = ["M", "T", "W", "T", "F", "S", "S"];
    const colX = (i: number) => 54 + i * 62;
    initials.forEach((letter, i) => {
        html += '<span class="sp-sp-abs" style="' + box(colX(i) - 20, 74, 40, 22) + "text-align:center;font-size:" +
            u(16) + ';color:rgba(255,255,255,.6)">' + letter + "</span>";
    });
    const first = (new Date(year, month, 1).getDay() + 6) % 7;
    const days = new Date(year, month + 1, 0).getDate();
    for (let day = 1; day <= days; ++day) {
        const cell = first + day - 1;
        const cx = colX(cell % 7), cy = 119 + Math.floor(cell / 7) * 38;
        if (day === today)
            html += '<span class="sp-sp-abs" style="' + box(cx - 16, cy - 16, 32, 32) +
                'border-radius:50%;background:#ff5e57"></span>';
        html += '<span class="sp-sp-abs" style="' + box(cx - 20, cy - 12, 40, 24) + "text-align:center;font-size:" +
            u(20) + ';line-height:1.2">' + day + "</span>";
    }
    html += glass(12, 306, 456, 50, 18);
    html += '<span class="sp-sp-abs" style="' + box(26, 318, 6, 26) + 'border-radius:3px;background:#6aa9ff"></span>';
    html += textAt(44, 312, 19, "Dentist");
    html += textAt(44, 334, 15, "Today 16:30", "color:rgba(255,255,255,.7)");
    html += glass(12, 364, 456, 50, 18);
    html += '<span class="sp-sp-abs" style="' + box(26, 376, 6, 26) + 'border-radius:3px;background:#34d17b"></span>';
    html += textAt(44, 370, 19, "Gym");
    html += textAt(44, 392, 15, "Tomorrow 07:00", "color:rgba(255,255,255,.7)");
    return html;
}

// The weather forecast sheet with sample values.
function weatherHtml(): string {
    let html = '<span class="sp-sp-abs" style="inset:0;background:linear-gradient(#3f7fd0,#2a4f93)"></span>';
    html += topRow("London", "Sunny · feels like 29°");
    html += '<span class="sp-sp-text" style="top:' + u(62) + ";font-size:" + u(70) + ';font-weight:300;line-height:1">27°</span>';
    const days: Array<[string, string, string]> = [["YESTERDAY", "27°", "25°"], ["TODAY", "27°", "21°"], ["TOMORROW", "27°", "22°"]];
    days.forEach(([label, high, low], i) => {
        const x = 12 + i * 155;
        html += glass(x, 158, 146, 166, 24, i === 1 ? "background:rgba(255,255,255,.22)" : "");
        html += '<span class="sp-sp-abs" style="' + box(x, 170, 146, 22) + "text-align:center;letter-spacing:" + u(1) +
            ";font-size:" + u(16) + ';color:rgba(255,255,255,.8)">' + label + "</span>";
        html += '<span class="sp-sp-abs" style="' + box(x + 14, 200, 30, 30) + 'color:#ffd23f">' + svg("sunPath", 30) + "</span>";
        html += textAt(x + 26, 242, 30, high + ' <span style="font-size:' + u(20) + ';color:rgba(255,255,255,.75)">' +
            low + "</span>", "font-weight:300");
        html += '<span class="sp-sp-abs" style="' + box(x, 280, 146, 40) + "text-align:center;font-size:" + u(16) +
            ';line-height:1.2">Sunny<br><span style="color:rgba(255,255,255,.75)">Rain 0%</span></span>';
    });
    html += glass(12, 340, 456, 126);
    const hours: Array<[string, string]> = [["Now", "27°"], ["18:00", "27°"], ["20:00", "26°"], ["22:00", "25°"],
        ["00:00", "24°"], ["02:00", "23°"]];
    hours.forEach(([label, temp], i) => {
        const cx = 58 + i * 73;
        html += '<span class="sp-sp-abs" style="' + box(cx - 34, 350, 68, 22) + "text-align:center;font-size:" + u(16) +
            ';color:rgba(255,255,255,.8)">' + label + "</span>";
        html += '<span class="sp-sp-abs" style="' + box(cx - 11, 383, 22, 22) + 'color:' + (i ? "#fff" : "#ffd23f") + '">' +
            svg(i ? "moonPath" : "sunPath", 22) + "</span>";
        html += '<span class="sp-sp-abs" style="' + box(cx - 34, 418, 68, 26) + "text-align:center;font-size:" + u(20) +
            '">' + temp + "</span>";
    });
    return html;
}

const PREVIEW_LABELS: Readonly<Record<SheetPreviewKind, string>> = {
    now_playing: "Music player pop-up preview",
    timer: "Timer pop-up preview",
    settings: "Settings pop-up preview",
    app: "App pop-up preview",
    claude_usage: "Claude usage pop-up preview",
    trading: "TradingView chart pop-up preview",
    performance: "This PC pop-up preview",
    calendar: "Calendar pop-up preview",
    weather: "Weather forecast pop-up preview",
};
const NOTE_TOP: Readonly<Record<SheetPreviewKind, number>> = {
    now_playing: 176, timer: 214, settings: 392, app: 236, claude_usage: 340, trading: 318,
    performance: 150, calendar: 418, weather: 96,
};
const NOTE_TEXT: Readonly<Record<SheetPreviewKind, string>> = {
    now_playing: "Tapping this card on the panel opens this player.",
    timer: "Tapping this card on the panel opens this timer.",
    settings: "Tapping this card on the panel opens its settings.",
    app: "Tapping this card opens the app on the computer and this pop-up on the panel. " +
        "Its tiles are the first four cards of the app's shortcut page.",
    claude_usage: "Tapping this card opens the app and this pop-up. Sample numbers: the panel shows yours " +
        "from the desktop companion.",
    trading: "Tapping this card opens the app and this chart. Tap the chart on the panel to show the timeframes " +
        "(1m to 1W) and symbols. Sample prices: the panel shows the symbols set in the desktop companion.",
    performance: "Tapping this card on the panel opens \"This PC\". Sample numbers: the panel shows your " +
        "computer's, from the desktop companion.",
    calendar: "Tapping this card on the panel opens the calendar. Sample events: add your calendar link in the " +
        "desktop companion's feeds.json.",
    weather: "Tapping this card on the panel opens the forecast. Sample weather: the panel shows the place set " +
        "in the desktop companion.",
};

// Builds the picture for `kind`. The caller places it in the screen preview
// (position: relative) and removes it when the card is no longer selected.
export function renderSheetPreview(document: Document, kind: SheetPreviewKind,
                                   actions: SheetPreviewActions, context: SheetPreviewContext = {}): HTMLElement {
    ensureStyles(document);
    const overlay = document.createElement("div");
    overlay.className = "sp-sheet-preview";
    overlay.setAttribute("role", "group");
    overlay.setAttribute("aria-label", PREVIEW_LABELS[kind]);
    overlay.innerHTML = kind === "timer" ? timerHtml() : kind === "settings" ? settingsHtml()
        : kind === "app" ? appHtml(context) : kind === "claude_usage" ? claudeHtml()
        : kind === "trading" ? tradingHtml() : kind === "performance" ? performanceHtml()
        : kind === "calendar" ? calendarHtml() : kind === "weather" ? weatherHtml() : playerHtml();

    // The sheet's own close button (top left) is the way back, as on the panel.
    const close = document.createElement("button");
    close.type = "button";
    close.className = "sp-sp-round";
    close.setAttribute("aria-label", "Back to the layout");
    close.title = "Back to the layout";
    close.setAttribute("style", box(14, 12, 44, 44));
    close.innerHTML = svg(kind === "now_playing" ? "backPath" : "downPath", 26);
    close.addEventListener("click", (event) => {
        event.stopPropagation();
        actions.back();
    });
    overlay.appendChild(close);

    const note = document.createElement("div");
    note.className = "sp-sp-note";
    note.style.top = u(NOTE_TOP[kind]);
    const text = document.createElement("div");
    text.textContent = NOTE_TEXT[kind];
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
