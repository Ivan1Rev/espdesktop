// The `widget` card type (fork add-on, spec D1): one card type, option
// widget_kind picks what it shows. now_playing (mock-up 01) and tools are drawn
// by this firmware; the other kinds are declared already and show a
// placeholder (their icon and name) until a later phase builds them.

import { state } from "../state/app_instance";
import {
    cardContractAllowInSubpage,
    cardContractCardLabel,
    cardContractDefaultConfig,
    cardContractHidden,
    cardContractPickerKey,
} from "../generated/card_contract";
import { sizeColSpan } from "../model/grid";
import {
    WIDGET_KINDS,
    setWidgetOption,
    widgetFlag,
    widgetKind,
    widgetOptionRaw,
} from "../application/config_widget_options";
import type { CardRegistry } from "../application/card_registry";
import type { ControlsFieldsFeature } from "../application/controls_fields";

const CARD_GREEN = "#123a25";
const SPOTIFY_GREEN = "#1ed760";

function esc(value: string): string {
    return value.replace(/[&<>"']/g, (char) =>
        ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" } as Record<string, string>)[char]!);
}

function decode(value: string): string {
    try { return decodeURIComponent(value); } catch { return value; }
}

// App cards of the current layout (home page and folders), for the picker.
function layoutApps(): Array<[string, string]> {
    const seen = new Map<string, string>();
    const consider = (card: any) => {
        if (!card || card.type !== "companion" || !card.entity || card.sensor) return;
        const entity = String(card.entity);
        if (/^(shortcut|stat|obs|media|window|input|output|app\.volume|url|webapp)\./.test(entity) || entity.includes("+"))
            return;
        if (!seen.has(entity)) seen.set(entity, card.label || entity);
    };
    for (const card of (state as any).buttons || []) consider(card);
    for (const page of Object.values((state as any).subpages || {}) as any[]) {
        for (const card of (page && page.buttons) || []) consider(card);
    }
    return Array.from(seen.entries());
}

// Drawn like widget_now_playing.cpp on the panel (mock-up 01), with a neutral
// music note where the album cover goes: the editor has no song. Sizes are in
// card-height units (the panel's card is 136 px tall).
function nowPlayingPreview(wide: boolean, background: string): string {
    const h = (px: number) => (px / 1.36).toFixed(2) + "cqh";
    const cover = (side: number, radius: number) =>
        '<span style="flex:none;width:' + h(side) + ';height:' + h(side) + ';border-radius:' + h(radius) + ';' +
        'background:rgba(255,255,255,.1);display:flex;align-items:center;justify-content:center;color:' +
        SPOTIFY_GREEN + '"><span class="mdi mdi-music" style="font-size:' + h(side * 0.42) + ';line-height:1"></span></span>';
    // The outer span is the size container; container units inside it refer
    // to it, so the layout itself sits on an inner span.
    const outer = '<span class="sp-widget-preview" style="position:absolute;inset:0;border-radius:inherit;' +
        'background:' + background + ';container-type:size;overflow:hidden">';
    const base = 'position:absolute;inset:0;box-sizing:border-box;';
    if (wide) {
        return outer + '<span style="' + base +
            'display:flex;align-items:center;gap:' + h(14) + ';padding:0 ' + h(16) + ';text-align:left">' +
            cover(104, 18) +
            '<span style="min-width:0;flex:1;display:flex;flex-direction:column;line-height:1.2">' +
            '<span style="font-size:' + h(13) + ';letter-spacing:.06em;color:' + SPOTIFY_GREEN + '">' +
            'SPOTIFY · PLAYING</span>' +
            '<span style="font-size:' + h(22) + ';margin-top:' + h(4) + ';color:#fff;white-space:nowrap;' +
            'overflow:hidden;text-overflow:ellipsis">Song title</span>' +
            '<span style="font-size:' + h(18) + ';color:rgba(255,255,255,.7);white-space:nowrap;overflow:hidden;' +
            'text-overflow:ellipsis">Artist</span>' +
            '<span style="height:' + h(4) + ';border-radius:' + h(2) + ';background:rgba(255,255,255,.28);' +
            'margin-top:' + h(12) + ';position:relative;overflow:hidden">' +
            '<span style="position:absolute;left:0;top:0;bottom:0;width:40%;background:#fff"></span></span>' +
            '</span></span></span>';
    }
    return outer + '<span style="' + base +
        'display:flex;flex-direction:column;align-items:center;justify-content:center;gap:' + h(6) + '">' +
        cover(88, 14) +
        '<span style="font-size:' + h(18) + ';color:#fff;max-width:92%;white-space:nowrap;overflow:hidden;' +
        'text-overflow:ellipsis">Song title</span>' +
        '</span></span>';
}

export function registerWidgetCardTypes(registry: CardRegistry, fields: ControlsFieldsFeature): void {
    const { fieldLabel } = fields;
    registry.register("widget", {
        label: function (this: any) { return cardContractCardLabel("widget"); },
        allowInSubpage: function (this: any) { return cardContractAllowInSubpage("widget"); },
        pickerKey: function (this: any) { return cardContractPickerKey("widget"); },
        hidden: function (this: any) { return cardContractHidden("widget"); },
        defaultConfig: function (this: any) { return cardContractDefaultConfig("widget"); },
        // `mode` only names the settings dialog after the kind ("Spotify Widget").
        cardMetadata: {
            preview: { badge: "widgets" },
            mode: {
                options: WIDGET_KINDS.map((kind) => [kind.value, kind.label + " widget"]),
                value: (b: any) => widgetKind(b && b.options).value,
            },
        },
        onSelect: function (this: any, b?: any) {
            if (!b) return;
            b.entity = "";
            b.icon = "Auto";
            b.icon_on = "Auto";
            b.sensor = "";
            b.unit = "";
            b.precision = "";
            b.options = setWidgetOption(b.options, "widget_kind", widgetKind(b.options).value);
        },
        renderPreview: function (this: any, b?: any, helpers?: any) {
            const kind = widgetKind(b && b.options);
            if (kind.value === "now_playing") {
                const colour = helpers && helpers.cardBackgroundColor ? "#" + helpers.cardBackgroundColor : CARD_GREEN;
                return {
                    iconHtml: nowPlayingPreview(sizeColSpan(helpers && helpers.cardSize) >= 2, colour),
                    labelHtml: "",
                    labelEditable: false,
                };
            }
            const label = (b && b.label) || kind.label;
            return {
                iconHtml: '<span class="sp-btn-icon mdi mdi-' + kind.icon + '"' +
                    (kind.built ? "" : ' style="opacity:.55"') + '></span>',
                labelHtml: '<span class="sp-btn-label">' + esc(kind.built ? label : kind.label) + '</span>',
            };
        },
        renderSettings: function (this: any, panel?: any, b?: any, _slot?: any, helpers?: any) {
            if (!panel || !b) return;
            const document = panel.ownerDocument;
            const save = () => {
                helpers.saveField("options", b.options);
                render();
            };

            const kindField = document.createElement("div");
            kindField.className = "sp-field";
            const kindSelect = document.createElement("select");
            kindSelect.className = "sp-select";
            kindSelect.id = helpers.idPrefix + "widget-kind";
            kindField.appendChild(fieldLabel("Kind", kindSelect.id));
            // Only the kinds this firmware draws, plus the saved one if it is not
            // built yet (so opening such a card does not change it).
            const savedKind = widgetKind(b.options);
            for (const kind of WIDGET_KINDS) {
                if (!kind.built && kind.value !== savedKind.value) continue;
                const option = document.createElement("option");
                option.value = kind.value;
                option.textContent = kind.built ? kind.label : kind.label + " (coming later)";
                kindSelect.appendChild(option);
            }
            kindField.appendChild(kindSelect);
            const kindNote = document.createElement("div");
            kindNote.className = "sp-field-info-text";
            kindField.appendChild(kindNote);
            panel.appendChild(kindField);

            const extra = document.createElement("div");
            panel.appendChild(extra);

            // The generic Label field above: the Spotify widget shows the song,
            // not a label; the others show their name when the label is empty.
            // It may only join the document after this function returns.
            function applyLabelField(): void {
                const labelInput = document.getElementById(helpers.idPrefix + "label") as HTMLInputElement | null;
                const labelField = labelInput ? labelInput.closest(".sp-field") as HTMLElement | null : null;
                const kind = widgetKind(b.options);
                if (labelInput) labelInput.placeholder = kind.label;
                if (labelField) labelField.style.display = kind.value === "now_playing" ? "none" : "";
            }

            function render(): void {
                const kind = widgetKind(b.options);
                kindSelect.value = kind.value;
                applyLabelField();
                setTimeout(applyLabelField, 0);
                kindNote.textContent = kind.built ? ""
                    : "Not in this firmware yet: the card shows its icon and name and does nothing when tapped.";
                kindNote.style.display = kind.built ? "none" : "";
                extra.textContent = "";
                if (kind.value === "now_playing") {
                    const appField = document.createElement("div");
                    appField.className = "sp-field";
                    const appSelect = document.createElement("select");
                    appSelect.className = "sp-select";
                    appSelect.id = helpers.idPrefix + "widget-app";
                    appField.appendChild(fieldLabel("Also open this app on the computer", appSelect.id));
                    const current = decode(widgetOptionRaw(b.options, "widget_app"));
                    const apps = layoutApps();
                    if (current && !apps.some(([id]) => id === current)) {
                        // Not on any app card of this layout (the widget may have replaced it):
                        // a readable name from the id, e.g. linux.spotify -> Spotify.
                        const last = current.slice(current.lastIndexOf(".") + 1) || current;
                        apps.push([current, last.charAt(0).toUpperCase() + last.slice(1)]);
                    }
                    for (const [id, label] of [["", "None"] as [string, string], ...apps]) {
                        const option = document.createElement("option");
                        option.value = id;
                        option.textContent = label;
                        appSelect.appendChild(option);
                    }
                    appSelect.value = current;
                    const note = document.createElement("div");
                    note.className = "sp-field-info-text";
                    note.textContent = "A tap opens the Spotify player on the panel. The app chosen here opens on " +
                        "the computer too, but only when Spotify is not running yet. The song comes from the " +
                        "Linux companion with its Spotify extension.";
                    appField.appendChild(appSelect);
                    appField.appendChild(note);
                    appSelect.addEventListener("change", function () {
                        b.options = setWidgetOption(b.options, "widget_app",
                            appSelect.value ? encodeURIComponent(appSelect.value) : "");
                        save();
                    });
                    extra.appendChild(appField);
                }
                if (kind.value === "clock" || kind.value === "clock_analog") {
                    const flags: Array<[string, string]> = [["widget_seconds", "Show seconds"]];
                    if (kind.value === "clock") flags.push(["widget_am_pm", "Show AM / PM"], ["widget_no_date", "Hide the date"]);
                    for (const [flag, label] of flags) {
                        const row = document.createElement("label");
                        row.className = "sp-field sp-checkbox-row";
                        const box = document.createElement("input");
                        box.type = "checkbox";
                        box.checked = widgetFlag(b.options, flag);
                        box.addEventListener("change", function () {
                            b.options = setWidgetOption(b.options, flag, box.checked);
                            save();
                        });
                        row.appendChild(box);
                        row.appendChild(document.createTextNode(" " + label));
                        extra.appendChild(row);
                    }
                }
            }

            kindSelect.addEventListener("change", function () {
                b.options = setWidgetOption(b.options, "widget_kind", kindSelect.value);
                save();
            });
            render();
        },
    });
}
