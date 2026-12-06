// Editor previews of the clock, analog clock and date widgets (fork add-on,
// phase P1b). They follow the firmware's drawing (components/espdesktop/
// widget_clock.cpp, widget_clock_analog.cpp, widget_date.cpp): the same font
// sizes, the same choice between "seconds after the time" (wide) and
// "seconds under the time" (narrow), the same face and hands. Sizes are in
// panel pixels turned into container units of the card, so the preview scales
// with the editor. The previews tick with the computer's clock (one timer for
// all of them, only while one is on the page).

const RED = "#ff5e57";

// The panel's card sizes (480 x 480 screen, 3 x 3 grid).
function cardPixels(cols: number, rows: number): { w: number; h: number } {
    return { w: 150 * cols + 6 * (cols - 1), h: 136 * rows + 18 * (rows - 1) };
}

// Roboto metrics in em: digit advance, colon, digit height, descent, an
// average letter of the date line.
const DIGIT = 0.5625, COLON = 0.22, DIGIT_H = 0.711, DESCENT = 0.21, LETTER = 0.5;

interface Tier { main: number; second: number; suffix: number; date: number; }

// widget_clock.cpp tier_fonts(): biggest first.
const TIERS: readonly Tier[] = [
    { main: 110, second: 60, suffix: 34, date: 22 },
    { main: 70, second: 34, suffix: 22, date: 22 },
    { main: 60, second: 34, suffix: 22, date: 18 },
    { main: 40, second: 22, suffix: 18, date: 18 },
    { main: 34, second: 18, suffix: 18, date: 18 },
];

export interface ClockPreviewLayout {
    tier: Tier;
    stacked: boolean;
    longDate: boolean;
}

// choose_clock_layout() of widget_card_logic.h with estimated widths.
export function clockPreviewLayout(cols: number, rows: number, seconds: boolean, amPm: boolean,
    date: boolean): ClockPreviewLayout {
    const { w, h } = cardPixels(cols, rows);
    const width = w - 24, height = h - 20, maxMainH = Math.max(24, h * 0.34);
    for (const tier of TIERS) {
        const mainW = (4 * DIGIT + COLON) * tier.main + 2;
        const mainH = DIGIT_H * tier.main;
        const secondW = seconds ? (2 * DIGIT + COLON) * tier.second + 2 : 0;
        const secondH = DIGIT_H * tier.second;
        const suffixW = amPm ? Math.max(4, mainH / 8) + 1.5 * tier.suffix + 2 : 0;
        const dateH = (DIGIT_H + DESCENT) * tier.date;
        const gap = Math.max(6, mainH * 0.3);
        const shortDate = 10 * LETTER * tier.date, longDate = 22 * LETTER * tier.date;
        if (mainH > maxMainH || (date && shortDate > width)) continue;
        const dateBlock = date ? gap + dateH : 0;
        if (mainW + secondW + suffixW <= width && mainH + dateBlock <= height)
            return { tier, stacked: false, longDate: date && longDate <= width };
        if ((seconds || amPm) && mainW <= width && secondW + suffixW <= width &&
            mainH + gap + secondH + dateBlock <= height)
            return { tier, stacked: true, longDate: date && longDate <= width };
    }
    return { tier: TIERS[TIERS.length - 1]!, stacked: seconds || amPm, longDate: false };
}

const WEEKDAYS = ["Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"];
const MONTHS = ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October",
    "November", "December"];

export interface ClockText { main: string; seconds: string; suffix: string; }

// clock_parts() of widget_card_logic.h.
export function clockText(date: Date, use12h: boolean, amPm: boolean): ClockText {
    const hour = date.getHours(), minute = date.getMinutes(), second = date.getSeconds();
    const two = (n: number) => String(n).padStart(2, "0");
    if (use12h) {
        return { main: (hour % 12 || 12) + ":" + two(minute), seconds: ":" + two(second),
            suffix: amPm ? (hour >= 12 ? "PM" : "AM") : "" };
    }
    return { main: two(hour) + ":" + two(minute), seconds: ":" + two(second), suffix: "" };
}

export function dateText(date: Date, form: "long" | "short" | "caps" | "month" | "month_year" | "day_month"): string {
    const weekday = WEEKDAYS[date.getDay()]!, month = MONTHS[date.getMonth()]!;
    switch (form) {
        case "long": return weekday + " " + date.getDate() + " " + month;
        case "short": return weekday.slice(0, 3) + " " + date.getDate() + " " + month.slice(0, 3);
        case "caps": return weekday.slice(0, 3).toUpperCase();
        case "month": return month;
        case "month_year": return month + " " + date.getFullYear();
        case "day_month": return date.getDate() + " " + month;
    }
}

export interface WidgetPreviewColours { text: string; background: string; }

function outer(background: string): string {
    return '<span class="sp-widget-preview" style="position:absolute;inset:0;border-radius:inherit;' +
        'background:' + background + ';container-type:size;overflow:hidden">';
}

// --- Digital clock -----------------------------------------------------------

export function clockPreviewHtml(cols: number, rows: number, flags: { seconds: boolean; amPm: boolean; date: boolean },
    use12h: boolean, colours: WidgetPreviewColours, now: Date = new Date()): string {
    const { h } = cardPixels(cols, rows);
    const u = (px: number) => (px * 100 / h).toFixed(2) + "cqh";
    const layout = clockPreviewLayout(cols, rows, flags.seconds, flags.amPm, flags.date);
    const t = layout.tier;
    const text = clockText(now, use12h || flags.amPm, flags.amPm);
    const gap = Math.max(6, DIGIT_H * t.main * 0.3);
    const span = (part: string, size: number, weight: number, opacity: number, content: string, extra = "") =>
        '<span data-part="' + part + '" style="font-size:' + u(size) + ';font-weight:' + weight + ';opacity:' + opacity +
        ';line-height:1;white-space:nowrap' + extra + '">' + content + '</span>';
    const main = span("main", t.main, 300, 1, text.main);
    const seconds = flags.seconds ? span("seconds", t.second, 300, 0.63, text.seconds) : "";
    const suffix = flags.amPm ? span("suffix", t.suffix, 400, 0.63, text.suffix || "AM",
        ";margin-left:" + u(Math.max(4, DIGIT_H * t.main / 8))) : "";
    const row = (content: string) => '<span style="display:flex;align-items:baseline;justify-content:center">' +
        content + '</span>';
    let body = layout.stacked ? row(main) + (seconds || suffix
        ? '<span style="margin-top:' + u(gap * 0.4) + '">' + row(seconds + suffix) + '</span>' : "")
        : row(main + seconds + suffix);
    if (flags.date) {
        body += '<span data-part="date" style="display:block;margin-top:' + u(gap * 0.55) + ';font-size:' + u(t.date) +
            ';opacity:.84;white-space:nowrap">' + dateText(now, layout.longDate ? "long" : "short") + '</span>';
    }
    return outer(colours.background) +
        '<span data-wclock="digital" data-use12h="' + (use12h || flags.amPm ? 1 : 0) + '" data-ampm="' +
        (flags.amPm ? 1 : 0) + '" data-long="' + (layout.longDate ? 1 : 0) + '" style="position:absolute;inset:0;' +
        'display:flex;flex-direction:column;align-items:center;justify-content:center;text-align:center;color:' +
        colours.text + '">' + body + '</span></span>';
}

// --- Analog clock ------------------------------------------------------------

interface Face { cx: number; cy: number; r: number; showDate: boolean; textX: number; }

function analogFace(cols: number, rows: number, date: boolean): Face & { w: number; h: number } {
    const { w, h } = cardPixels(cols, rows);
    const pad = 14;
    const side = Math.max(24, Math.min(w, h) - 2 * pad);
    const textW = w - side - 3 * pad - 4;
    const showDate = date && w >= h * 1.5 && textW >= 12 * 0.52 * 22;
    const x = showDate ? pad + 4 : (w - side) / 2;
    return { w, h, cx: x + side / 2, cy: (h - side) / 2 + side / 2, r: side / 2, showDate, textX: x + side + pad + 4 };
}

function handLine(name: string, face: Face, angle: number, length: number, tail: number, width: number,
    colour: string): string {
    return '<line data-hand="' + name + '" x1="' + face.cx + '" y1="' + (face.cy + tail) + '" x2="' + face.cx +
        '" y2="' + (face.cy - length) + '" stroke="' + colour + '" stroke-width="' + width +
        '" stroke-linecap="round" transform="rotate(' + angle.toFixed(1) + ' ' + face.cx + ' ' + face.cy + ')"/>';
}

export function analogAngles(now: Date): { hour: number; minute: number; second: number } {
    return {
        hour: (now.getHours() % 12) * 30 + now.getMinutes() * 0.5,
        minute: now.getMinutes() * 6,
        second: now.getSeconds() * 6,
    };
}

export function analogPreviewHtml(cols: number, rows: number, flags: { seconds: boolean; date: boolean },
    colours: WidgetPreviewColours, now: Date = new Date()): string {
    const face = analogFace(cols, rows, flags.date);
    const r = face.r;
    // A darker face with a light rim, like the firmware's mix of the card colours.
    let svg = '<circle cx="' + face.cx + '" cy="' + face.cy + '" r="' + (r - 1) + '" fill="#000" fill-opacity=".35"/>' +
        '<circle cx="' + face.cx + '" cy="' + face.cy + '" r="' + (r - 1) + '" fill="none" stroke="' + colours.text +
        '" stroke-opacity=".16" stroke-width="' + Math.max(1, Math.floor(r / 26)) + '"/>';
    const outerR = r - Math.max(5, Math.floor(r / 8));
    for (let i = 0; i < 12; i++) {
        const quarter = i % 3 === 0;
        const length = quarter ? Math.max(6, Math.floor(r / 6)) : Math.max(4, Math.floor(r / 10));
        const a = i * Math.PI / 6;
        const x1 = face.cx + Math.sin(a) * (outerR - length), y1 = face.cy - Math.cos(a) * (outerR - length);
        const x2 = face.cx + Math.sin(a) * outerR, y2 = face.cy - Math.cos(a) * outerR;
        svg += '<line x1="' + x1.toFixed(1) + '" y1="' + y1.toFixed(1) + '" x2="' + x2.toFixed(1) + '" y2="' +
            y2.toFixed(1) + '" stroke="' + colours.text + '" stroke-opacity="' + (quarter ? 1 : 0.47) + '" stroke-width="' +
            (quarter ? Math.max(2, Math.floor(r / 22)) : 2) + '" stroke-linecap="round"/>';
    }
    const angles = analogAngles(now);
    svg += handLine("hour", face, angles.hour, r * 0.53, 0, Math.max(3, Math.floor(r * 0.08)), colours.text);
    svg += handLine("minute", face, angles.minute, r * 0.76, 0, Math.max(2, Math.floor(r * 0.06)), colours.text);
    if (flags.seconds) svg += handLine("second", face, angles.second, r * 0.82, r * 0.14,
        Math.max(2, Math.floor(r * 0.03)), RED);
    const dot = Math.max(6, Math.floor(r * 0.15)) | 1;
    svg += '<circle cx="' + face.cx + '" cy="' + face.cy + '" r="' + dot / 2 + '" fill="' +
        (flags.seconds ? RED : colours.text) + '"/>';
    if (face.showDate) {
        // widget_clock_analog.cpp: "WED" (18 px, red) over "2 December" (22 px).
        const capSmall = 18 * DIGIT_H, capBody = 22 * DIGIT_H, gap = 10;
        const top = (face.h - (capSmall + gap + capBody)) / 2;
        svg += '<text data-part="caps" x="' + face.textX + '" y="' + (top + capSmall).toFixed(1) +
            '" font-size="18" letter-spacing="1" fill="' + RED + '">' + dateText(now, "caps") + '</text>';
        svg += '<text data-part="day_month" x="' + face.textX + '" y="' + (top + capSmall + gap + capBody).toFixed(1) +
            '" font-size="22" fill="' + colours.text + '">' + dateText(now, "day_month") + '</text>';
    }
    return outer(colours.background) +
        '<svg data-wclock="analog" viewBox="0 0 ' + face.w + ' ' + face.h + '" preserveAspectRatio="xMidYMid meet" ' +
        'style="position:absolute;inset:0;width:100%;height:100%" aria-hidden="true">' + svg + '</svg></span>';
}

// --- Date --------------------------------------------------------------------

export function datePreviewHtml(cols: number, rows: number, colours: WidgetPreviewColours,
    now: Date = new Date()): string {
    const { w, h } = cardPixels(cols, rows);
    const u = (px: number) => (px * 100 / h).toFixed(2) + "cqh";
    // widget_date.cpp: the biggest number not taller than 36 % of the card.
    const maxH = Math.max(20, h * 0.36);
    const size = [110, 70, 60, 40, 34].find((px) => DIGIT_H * px <= maxH && 2 * DIGIT * px <= w - 20) || 34;
    const label = size === 110 ? 22 : 18;
    const gap = Math.max(8, DIGIT_H * size / 5);
    const wide = w >= h * 1.5;
    return outer(colours.background) +
        '<span data-wclock="date" data-wide="' + (wide ? 1 : 0) + '" style="position:absolute;inset:0;display:flex;' +
        'flex-direction:column;align-items:center;justify-content:center;text-align:center;line-height:1;color:' +
        colours.text + '">' +
        '<span data-part="caps" style="font-size:' + u(label) + ';letter-spacing:' + u(1) + ';color:' + RED + '">' +
        dateText(now, "caps") + '</span>' +
        '<span data-part="day" style="font-size:' + u(size) + ';font-weight:300;margin-top:' + u(gap * 0.6) + '">' +
        now.getDate() + '</span>' +
        '<span data-part="month" style="font-size:' + u(label) + ';opacity:.8;margin-top:' + u(gap * 0.6) + '">' +
        dateText(now, wide ? "month_year" : "month") + '</span></span></span>';
}

// --- Ticking -----------------------------------------------------------------

function refresh(root: Element, now: Date): void {
    const kind = root.getAttribute("data-wclock");
    const setText = (part: string, text: string) => {
        const node = root.querySelector('[data-part="' + part + '"]');
        if (node && node.textContent !== text) node.textContent = text;
    };
    if (kind === "digital") {
        const text = clockText(now, root.getAttribute("data-use12h") === "1", root.getAttribute("data-ampm") === "1");
        setText("main", text.main);
        setText("seconds", text.seconds);
        if (text.suffix) setText("suffix", text.suffix);
        setText("date", dateText(now, root.getAttribute("data-long") === "1" ? "long" : "short"));
    } else if (kind === "analog") {
        const angles = analogAngles(now);
        for (const name of ["hour", "minute", "second"] as const) {
            const hand = root.querySelector('[data-hand="' + name + '"]');
            if (!hand) continue;
            const transform = hand.getAttribute("transform") || "";
            const next = transform.replace(/rotate\([^ ]+/, "rotate(" + angles[name].toFixed(1));
            if (next !== transform) hand.setAttribute("transform", next);
        }
        setText("caps", dateText(now, "caps"));
        setText("day_month", dateText(now, "day_month"));
    } else if (kind === "date") {
        setText("caps", dateText(now, "caps"));
        setText("day", String(now.getDate()));
        setText("month", dateText(now, root.getAttribute("data-wide") === "1" ? "month_year" : "month"));
    }
}

let ticker: ReturnType<typeof setInterval> | null = null;

// Called when a preview is drawn; the timer stops by itself once no clock
// preview is left on the page.
export function ensureWidgetClockTicker(): void {
    if (ticker !== null || typeof document === "undefined" || typeof setInterval !== "function") return;
    ticker = setInterval(() => {
        const roots = document.querySelectorAll("[data-wclock]");
        if (roots.length === 0) {
            if (ticker !== null) clearInterval(ticker);
            ticker = null;
            return;
        }
        const now = new Date();
        roots.forEach((root) => refresh(root, now));
    }, 1000);
}
