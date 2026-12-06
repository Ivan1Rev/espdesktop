// Editor preview of the weather widget (fork add-on, phase P3, mock-up 02;
// phase N15: minimal by default).
// It follows the firmware's drawing (components/espdesktop/widget_weather.cpp):
// small card = icon, temperature, wording; wide card = icon, big temperature
// with a small unit, "Sunny · 26° / 18°" and a "Tomorrow" column; 2 x 2 card =
// the wide block without the right column and a three-day row under it. The
// editor has no weather data, so the preview shows a fixed sample (24 °C,
// sunny). Sizes are panel pixels turned into container units of the card.

export interface WeatherPreviewColours { text: string; background: string; }

const SUN = "#ffd25a";

// The panel's card sizes (480 x 480 screen, 3 x 3 grid), as widget_clock_preview.ts.
function cardPixels(cols: number, rows: number): { w: number; h: number } {
    return { w: 150 * cols + 6 * (cols - 1), h: 136 * rows + 18 * (rows - 1) };
}

// weather_logic.h widget_layout().
export function weatherPreviewLayout(cols: number, rows: number): "compact" | "wide" | "large" {
    const { w, h } = cardPixels(cols, rows);
    if (w >= 250 && h >= 250) return "large";
    if (w >= h * 1.5 && w >= 220) return "wide";
    return "compact";
}

function outer(background: string): string {
    return '<span class="sp-widget-preview" title="Sample weather: the panel shows what the desktop companion sends" ' +
        'style="position:absolute;inset:0;border-radius:inherit;background:' + background +
        ';container-type:size;overflow:hidden">';
}

// Phase N15 (owner's note 16): the default card is minimal: today's
// temperature big (Light 70 / 60 / 40, the biggest that fits, as
// widget_weather.cpp layout_minimal) and one small line with a small icon and
// the place. `details` ("Show details") gives the P3 look below.
export function weatherPreviewHtml(cols: number, rows: number, colours: WeatherPreviewColours,
                                   details = false): string {
    const { w, h } = cardPixels(cols, rows);
    const u = (px: number) => (px * 100 / h).toFixed(2) + "cqh";
    const layout = weatherPreviewLayout(cols, rows);
    const secondary = "opacity:.68";
    const icon = (slug: string, px: number, colour: string) =>
        '<span class="mdi mdi-' + slug + '" style="font-size:' + u(px) + ';line-height:1;color:' + colour + '"></span>';
    const base = 'position:absolute;inset:0;box-sizing:border-box;line-height:1.15;color:' + colours.text + ';';

    if (!details) {
        // "-88°" is about 2.1 x the font size wide in Roboto Light.
        const size = [70, 60, 40].find((px) => px * 2.1 <= w - 16 && px * 0.72 + 8 + 21 <= h - 16) ?? 40;
        return outer(colours.background) + '<span style="' + base +
            'display:flex;flex-direction:column;align-items:center;justify-content:center;gap:' + u(4) + '">' +
            '<span style="font-size:' + u(size) + ';font-weight:300;line-height:1">24°</span>' +
            '<span style="display:flex;align-items:center;gap:' + u(6) + ';font-size:' + u(18) + ';' + secondary +
            '">' + icon("weather-sunny", 24, SUN) + '<span style="opacity:1">London</span></span></span></span>';
    }

    if (layout === "compact") {
        return outer(colours.background) + '<span style="' + base +
            'display:flex;flex-direction:column;align-items:center;justify-content:center;gap:' + u(6) + '">' +
            icon("weather-sunny", 44, SUN) +
            '<span style="font-size:' + u(40) + ';font-weight:300">24°</span>' +
            '<span style="font-size:' + u(18) + ';' + secondary + '">Sunny</span></span></span>';
    }

    const block = '<span style="display:flex;align-items:center;gap:' + u(12) + ';min-width:0">' +
        icon("weather-sunny", 44, SUN) +
        '<span style="display:flex;flex-direction:column;min-width:0;gap:' + u(6) + '">' +
        '<span style="white-space:nowrap"><span style="font-size:' + u(40) + ';font-weight:300">24</span>' +
        '<span style="font-size:' + u(18) + ';vertical-align:top;' + secondary + '">°C</span></span>' +
        '<span style="font-size:' + u(18) + ';white-space:nowrap;' + secondary + '">Sunny · 26° / 18°</span>' +
        '</span></span>';

    if (layout === "wide") {
        return outer(colours.background) + '<span style="' + base +
            'display:flex;align-items:center;justify-content:space-between;padding:0 ' + u(14) + '">' + block +
            '<span style="display:flex;flex-direction:column;align-items:center;gap:' + u(5) + '">' +
            icon("weather-partly-cloudy", 24, colours.text) +
            '<span style="font-size:' + u(18) + '">Tomorrow</span>' +
            '<span style="font-size:' + u(22) + '">25°</span></span></span></span>';
    }

    const day = (label: string, slug: string, colour: string, temps: string, strong: boolean) =>
        '<span style="flex:1;display:flex;flex-direction:column;align-items:center;gap:' + u(8) + '">' +
        '<span style="font-size:' + u(18) + ';' + (strong ? "" : secondary) + '">' + label + '</span>' +
        icon(slug, 24, colour) +
        '<span style="font-size:' + u(18) + '">' + temps + '</span></span>';
    return outer(colours.background) + '<span style="' + base + 'display:flex;flex-direction:column;padding:0 ' +
        u(14) + '">' +
        '<span style="flex:0 0 52%;display:flex;align-items:center;justify-content:center">' + block + '</span>' +
        '<span style="height:1px;background:currentColor;opacity:.16"></span>' +
        '<span style="flex:1;display:flex;align-items:center">' +
        day("Yesterday", "weather-partly-cloudy", colours.text, "25°  17°", false) +
        day("Today", "weather-sunny", SUN, "26°  18°", true) +
        day("Tomorrow", "weather-rainy", colours.text, "23°  17°", false) +
        '</span></span></span>';
}
