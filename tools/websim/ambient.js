/* Whether a document has SPEC 9's ambient class of motion - content that
 * keeps changing on its own, so a resumed session and a cold boot of the
 * "same" moment may legitimately differ. Shared by every websim test that
 * tells that apart from a document with nothing moving, so a real drift or
 * broken resume is a genuine failure, not one hand-rolled copy per test
 * file. `flow` (`"motion":{"kind":"flow"}`, UI-36) and a `points`
 * coordinate referencing `tick` (UI-43, no `motion` block of its own) are
 * the two mechanisms today; both are covered. */

export function hasAmbientMotion(doc) {
    const s = String(doc);
    if (/"motion"\s*:\s*\{[^}]*"kind"\s*:\s*"flow"/.test(s)) return true;
    const exprs = s.match(/"expr"\s*:\s*"[^"]*"/g) || [];
    return exprs.some((e) => /\btick\b/.test(e));
}
