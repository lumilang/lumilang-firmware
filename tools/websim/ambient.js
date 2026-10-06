/* Whether a document has SPEC 9's ambient class of motion - content that
 * keeps changing on its own, so a resumed session and a cold boot of the
 * "same" moment may legitimately differ. Shared by every websim test that
 * tells that apart from a document with nothing moving, so a real drift or
 * broken resume is a genuine failure, not one hand-rolled copy per test
 * file. `flow` (`"motion":{"kind":"flow"}`, UI-36), a `points` coordinate
 * referencing `g.uptime` or its alias `tick` directly (UI-43), and one referencing `progress`
 * (UI-44 - itself driven by the uptime every frame via a caller-supplied
 * `period`, so an expression naming only `progress` is exactly as ambient
 * as one naming `g.uptime` outright, with no literal `g.uptime` token in its
 * source to match on), and a `while` look with `repeat: -1` (UI-66, runs
 * while its key holds; the examples boot with it held) are covered. */

export function hasAmbientMotion(doc) {
    const s = String(doc);
    if (/"motion"\s*:\s*\{[^}]*"kind"\s*:\s*"flow"/.test(s)) return true;
    if (hasLoopingLook(s)) return true;
    const exprs = s.match(/"expr"\s*:\s*"[^"]*"/g) || [];
    return exprs.some((e) => /(?<![\w.])(g\.uptime|tick|progress)(?![\w])/.test(e));
}

/* A `while` look with `repeat: -1`: its phase counts from when the look came on, so it is ambient on a clock of its own. */
export function hasLoopingLook(doc) {
    return /"repeat"\s*:\s*-1\b/.test(String(doc));
}
