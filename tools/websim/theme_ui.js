/* The page's theme picker: a seed, a direction and a mode, or a random draw, put on the panel as the
 * dn/lumilang/theme message @lumilang/theme writes, and the renderer's report beside the one
 * lumilang-theme predicts. UI only: every colour here is lumilang-theme's or the renderer's. @req UI-46 */
import { DEFAULT, DIRECTIONS, MODES, derive, floors, contrast, parseThemeId, randomTheme, toThemeMessage }
    from "./lumilang-theme/theme.js";

const $ = (id) => document.getElementById(id);
let theme = null;                        // null: the panel's own theme, no message
let panelDirection = DEFAULT.direction;  // the renderer's, read off its @@PANEL report

/** The --theme-msg for the next render; null for the panel's own theme, or a theme no colour satisfies. */
export function themeMessage() {
    return theme && !derive(theme).error ? JSON.stringify(toThemeMessage(theme)) : null;
}

function option(select, value, label) {
    const o = document.createElement("option");
    o.value = value;
    o.textContent = label;
    select.append(o);
}

function swatches(tokens) {
    $("theme_swatches").replaceChildren(...Object.entries(tokens).map(([k, hex]) => {
        const s = document.createElement("span");
        s.className = "tswatch";
        s.title = `${k} ${hex}`;
        s.style.background = hex;
        return s;
    }));
    const tight = floors(theme.mode).map(({ pair: [a, b], floor }) => ({ a, b, floor, lc: Math.abs(contrast(tokens[a], tokens[b]).lc) }))
        .filter((p) => p.floor[0] > 0).sort((x, y) => (x.lc - x.floor[0]) - (y.lc - y.floor[0]))[0];
    $("theme_tight").textContent = `tightest ${tight.a}/${tight.b}: Lc ${tight.lc.toFixed(1)}, floor ${tight.floor[0]}`;
}

/* The controls show `theme`; `null` greys them out and empties the swatches. */
function paint() {
    $("theme_on").checked = !!theme;
    for (const id of ["theme_seed", "theme_dir", "theme_mode"]) $(id).disabled = !theme;
    if (!theme) {
        $("theme_swatches").replaceChildren();
        $("theme_tight").textContent = "";
        return;
    }
    $("theme_seed").value = theme.seed;
    $("theme_dir").value = theme.direction;
    $("theme_mode").value = theme.mode;
    const d = derive(theme);
    if (d.error) {
        $("theme_swatches").replaceChildren();
        $("theme_tight").textContent = `refused, the panel keeps its theme: ${d.error.message}`;
        return;
    }
    swatches(d.tokens);
}

/** Builds the controls; `changed()` renders again with the new message. */
export function initThemePicker(changed) {
    for (const d of DIRECTIONS) option($("theme_dir"), d.id, d.name);
    for (const m of MODES) option($("theme_mode"), m, m);
    const set = (next) => { theme = next; paint(); changed(); };
    const pick = () => set({ seed: $("theme_seed").value, direction: $("theme_dir").value, mode: $("theme_mode").value });
    $("theme_on").onchange = () => set($("theme_on").checked ? { ...DEFAULT, direction: panelDirection } : null);
    for (const id of ["theme_seed", "theme_dir", "theme_mode"]) $(id).onchange = pick;
    $("theme_random").onclick = () => set(randomTheme({ mode: theme?.mode ?? DEFAULT.mode }));
    paint();
}

/** The renderer's theme id and @@THEME report, against what lumilang-theme says the panel does with the message. */
export function showThemeReport(panelTheme, report) {
    panelDirection = parseThemeId(panelTheme)?.direction ?? panelDirection;
    if (!theme || !report || derive(theme).error) {
        $("theme_report").textContent = "";
        return;
    }
    const msg = toThemeMessage(theme);
    const want = derive({ seed: msg.seed, direction: panelDirection, mode: msg.mode, overrides: msg.colors });
    const same = report.error ? report.error === want.error?.message : report.theme === want.theme
        && JSON.stringify(report.walked) === JSON.stringify(want.walked) && JSON.stringify(report.refused) === JSON.stringify(want.refused);
    $("theme_report").textContent = `${report.theme}: ${Object.keys(report.walked ?? {}).length} walked, `
        + `${Object.keys(report.refused ?? {}).length} refused${report.error ? `, ${report.error}` : ""}`
        + (same ? " - as lumilang-theme predicts" : " - NOT what lumilang-theme predicts");
    $("theme_report").classList.toggle("err", !same);
}
