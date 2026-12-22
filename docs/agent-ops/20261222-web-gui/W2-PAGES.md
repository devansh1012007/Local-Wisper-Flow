# WEB GUI W2 (Wave B) — pages, gallery, CI + fixes record

Date: 2026-12-22 · Branch: `linux/ubuntu-24.04` · follows W1-BUILD.md.

## Wave composition (7 agents, parallel)

| Agent | Scope | Key outputs |
|---|---|---|
| W2-B1 | theme gallery | themes-gallery.ts (445), gallery.css (303); 20 live scoped previews |
| W2-B2 | home + playground | full dashboard (dictation simulation w/ cleanup), 9 labeled demos |
| W2-B3 | speech + cloud | all 16 speech keys + consent-gated cloud (5 keys), live gating |
| W2-B4 | cleanup + privacy + about | model gating, live badge swaps, honest privacy rows |
| W2-B5 | history + dictionary | search, expandable rows, destructive-confirm dialog, add dialogs |
| W2-B6 | snippets + profiles + insights | dialogs, 7-day SVG bar chart from real history, share bars |
| W2-B7 | CI workflow + W1 fixes | gui.yml (pinned SHAs), toggle aria-labelledby, switcher labels, data-rubber fix, README |

## Integration fixes by the lead

1. **expand.ts root-cause fix** (found by B5+B6 independently): table
   expandable rows never bound — expand.ts only looked for direct-child
   `.row__detail` while `table.ts` renders the detail in the FOLLOWING
   sibling `tr.row-detail`. Added `findDetail()` (two shapes) + the matching
   CSS selector `[data-expand].is-expanded + .row-detail .row__detail`.
   The self-retiring page shims B5/B6 shipped stand down automatically
   (tabIndex −1 sentinel verified live: table row expands to full detail,
   aria-expanded managed by the module).
2. `tsc` clean on first compile; `dist/` rebuilt (agents are forbidden to
   build); 20/20 themes still pass the contrast gate.

## Runtime verification (headless Chromium)

- History: 8 expandable table rows bound by expand.ts (shim stood down);
   row click → aria:true, detail 114px, visible.
- Gallery: 20 cards, all previews scoped to their own palettes (computed
   bg #1a2332 ocean / #faf3e7 sunset / #12211a forest / #0a0a12 cyber /
   #0c1f17 emerald), active-theme card shows the badge.
- A11y fix verified: switches now announce "Local history" / "Log
   transcripts" (was empty names — W1 finding 1).
- Insights: 7-slot chart + By-app + Longest render from real mock history
   (no invented data; empty days are honest stubs).
- Zero console errors / page errors across all 12 routes + gallery.

## Open items for the review wave (W3)

1. [a11y] The status-badge word inside a row label leaks into the control's
   accessible name ("Log transcripts Not logged") — wire aria-labelledby to
   the text span only.
2. [contrast] `.btn--danger` (err-fill bg + white) measures 4.17:1 on
   slate-noir — under the 4.5 text law; either darken per-theme or switch
   to onAccent-style pairing.
3. [ux] `store.onChange` has no unsubscribe (pages avoid it; fix the shape
   additively: `(): () => void`).
4. [component] `c.select` lacks a setValue API — the cloud gate currently
   rebuilds the select to revert an unconsented provider pick.
5. [component] Sliders/inputs do not self-roll-back visuals when a host
   save rejects (pages compensate per-control).
6. [cleanup] Remove the now-stand-down shims in history/dictionary/
   snippets/profiles pages (TEMPORARY-marked) once a full pass confirms
   zero reliance.
7. [data] Playground dialog demo host lingers in the DOM (harmless, reuse).
