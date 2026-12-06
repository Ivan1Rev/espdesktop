// The `widget` card type (fork add-on, spec D1): its options. The firmware's
// widget_card_logic.h (normalize_options) does exactly the same; the shared
// fixtures in common/config/widget_card_normalization_fixtures.json keep the
// two in step.

export interface WidgetKind {
    readonly value: string;
    readonly label: string;
    readonly icon: string;   // mdi icon slug for the editor preview
    readonly built: boolean; // drawn by this firmware (the others show a placeholder)
}

// The order of the contract's widget_kind values (product/v2/cards/widget.json).
export const WIDGET_KINDS: readonly WidgetKind[] = [
    { value: "now_playing", label: "Music", icon: "music", built: true },
    { value: "tools", label: "Games & tools", icon: "gamepad-variant", built: true },
    { value: "clock", label: "Clock", icon: "clock-outline", built: true },
    { value: "clock_analog", label: "Analog clock", icon: "progress-clock", built: true },
    { value: "weather", label: "Weather", icon: "weather-sunny", built: true },
    { value: "date", label: "Date", icon: "calendar", built: true },
    { value: "performance", label: "Performance", icon: "gauge", built: true },
    { value: "settings", label: "Settings", icon: "cog-outline", built: true },
    { value: "timer", label: "Timer", icon: "timer-outline", built: true },
    { value: "layouts", label: "Layouts", icon: "view-grid", built: true },
];

// The "Choose Card" dialog shows every built kind as a card type of its own,
// so nobody has to know about kinds (button_settings.ts). Kinds that are not
// built yet are left out.
export interface WidgetPickerTile {
    readonly kind: string;
    readonly key: string;
    readonly label: string;
    readonly icon: string;
    readonly description: string;
}

export const WIDGET_PICKER_TILES: readonly WidgetPickerTile[] = [
    { kind: "now_playing", key: "widget_now_playing", label: "Music", icon: "music",
        description: "Song, artist and cover from Spotify, SoundCloud, YouTube Music, Apple Music and other " +
            "players; tap opens the player." },
    { kind: "timer", key: "widget_timer", label: "Timer", icon: "timer-outline",
        description: "Shows the time left; tap opens the timer on the panel." },
    { kind: "tools", key: "widget_tools", label: "Games & tools", icon: "gamepad-variant",
        description: "Tap opens the launcher on the panel: four games (Merge, Snake, Tic-tac-toe, Pairs), their best scores, calculator, timer and calendar." },
    { kind: "clock", key: "widget_clock", label: "Clock", icon: "clock-outline",
        description: "The time, with seconds, AM / PM and the date if you want them." },
    { kind: "clock_analog", key: "widget_clock_analog", label: "Analog clock", icon: "progress-clock",
        description: "A clock face with hands; a red second hand if you want it." },
    { kind: "date", key: "widget_date", label: "Date", icon: "calendar",
        description: "Today as a calendar leaf with your next event; tap opens the calendar on the panel." },
    { kind: "weather", key: "widget_weather", label: "Weather", icon: "weather-sunny",
        description: "Today's temperature from the desktop companion; tap opens the forecast on the panel." },
    { kind: "performance", key: "widget_performance", label: "Performance", icon: "gauge",
        description: "CPU, GPU and memory load with graphs; tap opens \"This PC\" on the panel." },
    { kind: "settings", key: "widget_settings", label: "Settings", icon: "cog-outline",
        description: "Tap opens the panel's settings: brightness, warm light and the top bar." },
    { kind: "layouts", key: "widget_layouts", label: "Layouts", icon: "view-grid",
        description: "Tap opens your saved layouts on the panel: switch between them or save the one on screen." },
];

export const WIDGET_DEFAULT_KIND = "now_playing";
export const WIDGET_FLAGS = ["widget_seconds", "widget_am_pm", "widget_no_date", "widget_cover", "widget_details"] as const;

function tokens(options: string | null | undefined): string[] {
    return String(options || "").split(",").filter(Boolean);
}

export function widgetOptionRaw(options: string | null | undefined, key: string): string {
    const prefix = key + "=";
    for (const token of tokens(options)) {
        if (token.startsWith(prefix)) return token.slice(prefix.length);
    }
    return "";
}

export function widgetFlag(options: string | null | undefined, key: string): boolean {
    return tokens(options).includes(key);
}

export function widgetKind(options: string | null | undefined): WidgetKind {
    const value = widgetOptionRaw(options, "widget_kind");
    return WIDGET_KINDS.find((kind) => kind.value === value) || WIDGET_KINDS[0]!;
}

// Hook normalize_widget_options: widget_kind always present and known,
// widget_app when set, the clock flags when set, in the contract's order.
export function normalizeWidgetOptions(options: string | null | undefined): string {
    const out = ["widget_kind=" + widgetKind(options).value];
    const app = widgetOptionRaw(options, "widget_app");
    if (app) out.push("widget_app=" + app);
    for (const flag of WIDGET_FLAGS) if (widgetFlag(options, flag)) out.push(flag);
    return out.join(",");
}

// Sets (or with "" / false removes) one widget option, keeping the rest normalised.
export function setWidgetOption(options: string | null | undefined, key: string, value: string | boolean): string {
    const kept = tokens(options).filter((token) => token !== key && !token.startsWith(key + "="));
    if (value === true) kept.push(key);
    else if (typeof value === "string" && value) kept.push(key + "=" + value);
    return normalizeWidgetOptions(kept.join(","));
}
