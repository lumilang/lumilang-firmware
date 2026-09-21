/* Whether a document has SPEC 9's ambient class of motion - content that
 * keeps changing on its own, so a resumed session and a cold boot of the
 * "same" moment may legitimately differ. Shared by every websim test that
 * tells that apart from a document with nothing moving, so a real drift or
 * broken resume is a genuine failure, not one hand-rolled copy per test
 * file. `flow` (`"motion":{"kind":"flow"}`, UI-36), a `points` coordinate
 * referencing `tick` directly (UI-43), and one referencing `progress`
 * (UI-44 - itself driven by `tick` every frame via a caller-supplied
 * `period`, so an expression naming only `progress` is exactly as ambient
 * as one naming `tick` outright, with no literal `tick` token in its
 * source to match on) are the three mechanisms today; all three are
 * covered. */

export function hasAmbientMotion(doc) {
    const s = String(doc);
    if (/"motion"\s*:\s*\{[^}]*"kind"\s*:\s*"flow"/.test(s)) return true;
    const exprs = s.match(/"expr"\s*:\s*"[^"]*"/g) || [];
    return exprs.some((e) => /\btick\b/.test(e) || /\bprogress\b/.test(e));
}
