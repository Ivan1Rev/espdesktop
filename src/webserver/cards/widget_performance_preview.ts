// Editor preview of the performance widget (fork add-on, phase P7, mock-up 02).
// It follows the firmware's drawing (components/espdesktop/widget_performance.cpp):
// small card = "37%" big, a sparkline and "Processor"; wide card = CPU / GPU /
// RAM bars with percentages and the CPU temperature at the right; 2 x 2 card =
// four mini tiles (CPU, GPU, memory, network) with graphs. The editor has no
// data from the computer, so the preview shows fixed sample values. Sizes are
// panel pixels turned into container units of the card.

export interface PerformancePreviewColours { text: string; background: string; }

const CPU = "#6aa9ff";
const GPU = "#b98cff";
const MEMORY = "#5fd6a3";
const NETWORK = "#ffb340";

// A made-up minute of samples (0..100), the same shape as mock-up 09.
const SAMPLE_SERIES: Record<string, number[]> = {
    cpu: [30, 33, 37, 34, 36, 29, 25, 24, 22, 25, 33, 35, 28, 23, 20, 22, 19, 15, 21, 18, 14, 14, 22, 25, 21, 23, 22, 18, 15, 16],
    gpu: [42, 48, 45, 40, 43, 46, 41, 46, 54, 60, 55, 62, 64, 68, 63, 61, 55, 54, 52, 47, 53, 51, 46, 44, 49, 54, 53, 54, 53, 50],
    memory: [34, 34, 34, 35, 35, 35, 35, 35, 36, 36, 36, 35, 36, 36, 37, 36, 37, 36, 37, 36, 36, 36, 35, 35, 34, 35, 35, 36, 36, 36],
    network: [30, 32, 38, 40, 62, 50, 33, 22, 18, 10, 14, 10, 9, 22, 30, 42, 28, 20, 24, 24, 32, 40, 48, 46, 32, 26, 36, 22, 24, 28],
};

function cardPixels(cols: number, rows: number): { w: number; h: number } {
    return { w: 150 * cols + 6 * (cols - 1), h: 136 * rows + 18 * (rows - 1) };
}

// widget_performance.cpp layout_for().
export function performancePreviewLayout(cols: number, rows: number): "compact" | "wide" | "large" {
    const { w, h } = cardPixels(cols, rows);
    if (w >= 250 && h >= 250) return "large";
    if (w >= h * 1.5 && w >= 220) return "wide";
    return "compact";
}

function outer(background: string): string {
    return '<span class="sp-widget-preview" title="Sample values: the panel shows what the desktop companion sends" ' +
        'style="position:absolute;inset:0;border-radius:inherit;background:' + background +
        ';container-type:size;overflow:hidden">';
}

// An SVG graph of a sample series: the line, and the faint area under it.
function graph(series: number[], colour: string, fill: boolean): string {
    const n = series.length;
    const points = series.map((v, i) => (i * 100 / (n - 1)).toFixed(2) + "," + (100 - v).toFixed(2)).join(" ");
    const area = fill ? '<polygon points="0,100 ' + points + ' 100,100" fill="' + colour + '" fill-opacity=".28"/>' : "";
    return '<svg viewBox="0 0 100 100" preserveAspectRatio="none" style="display:block;width:100%;height:100%">' +
        area + '<polyline points="' + points + '" fill="none" stroke="' + colour +
        '" stroke-width="2" vector-effect="non-scaling-stroke" stroke-linejoin="round" stroke-linecap="round"/></svg>';
}

export function performancePreviewHtml(cols: number, rows: number, colours: PerformancePreviewColours): string {
    const { h } = cardPixels(cols, rows);
    const u = (px: number) => (px * 100 / h).toFixed(2) + "cqh";
    const layout = performancePreviewLayout(cols, rows);
    const secondary = "opacity:.68";
    const base = 'position:absolute;inset:0;box-sizing:border-box;line-height:1.15;color:' + colours.text + ';';

    if (layout === "compact") {
        return outer(colours.background) + '<span style="' + base +
            'display:flex;flex-direction:column;align-items:center;justify-content:center;gap:' + u(8) + '">' +
            '<span style="font-size:' + u(40) + ';font-weight:300">16%</span>' +
            '<span style="width:80%;height:' + u(24) + '">' + graph(SAMPLE_SERIES.cpu!, CPU, false) + '</span>' +
            '<span style="font-size:' + u(18) + ';' + secondary + '">Processor</span></span></span>';
    }

    if (layout === "wide") {
        const row = (label: string, value: number, colour: string) =>
            '<span style="display:flex;align-items:center;gap:' + u(10) + '">' +
            '<span style="width:' + u(36) + ';font-size:' + u(18) + ';' + secondary + '">' + label + '</span>' +
            '<span style="flex:1;height:' + u(10) + ';border-radius:' + u(5) + ';' +
            'background:color-mix(in srgb, currentColor 18%, transparent);position:relative;overflow:hidden">' +
            '<span style="position:absolute;left:0;top:0;bottom:0;width:' + value + '%;background:' + colour +
            ';border-radius:inherit"></span></span>' +
            '<span style="width:' + u(52) + ';text-align:right;font-size:' + u(22) + '">' + value + '%</span></span>';
        return outer(colours.background) + '<span style="' + base +
            'display:flex;align-items:center;gap:' + u(10) + ';padding:0 ' + u(10) + ' 0 ' + u(16) + '">' +
            '<span style="flex:1;display:flex;flex-direction:column;gap:' + u(9) + '">' +
            row("CPU", 37, CPU) + row("GPU", 52, GPU) + row("RAM", 35, MEMORY) + '</span>' +
            '<span style="width:30%;display:flex;flex-direction:column;align-items:center;gap:' + u(8) + '">' +
            '<span style="font-size:' + u(40) + ';font-weight:300">61°</span>' +
            '<span style="font-size:' + u(18) + '">CPU temp</span></span></span></span>';
    }

    const tile = (label: string, value: string, series: number[], colour: string) =>
        '<span style="display:flex;flex-direction:column;min-width:0;min-height:0">' +
        '<span style="font-size:' + u(18) + ';letter-spacing:.06em;' + secondary + '">' + label + '</span>' +
        '<span style="font-size:' + u(22) + ';margin-top:' + u(6) + '">' + value + '</span>' +
        '<span style="flex:1;margin-top:' + u(8) + ';min-height:0">' + graph(series, colour, true) + '</span></span>';
    return outer(colours.background) + '<span style="' + base + 'display:grid;grid-template-columns:1fr 1fr;' +
        'grid-template-rows:1fr 1fr;gap:' + u(12) + ';padding:' + u(14) + '">' +
        tile("CPU", "37%", SAMPLE_SERIES.cpu!, CPU) + tile("GPU", "52%", SAMPLE_SERIES.gpu!, GPU) +
        tile("MEMORY", "35%", SAMPLE_SERIES.memory!, MEMORY) + tile("NETWORK", "12.4 MB/s", SAMPLE_SERIES.network!, NETWORK) +
        '</span></span>';
}
