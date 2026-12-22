# WEB GUI W6 — fix record (the W5 review wave)

Date: 2026-12-23 · Branch: `linux/ubuntu-24.04` · follows W5-REVIEW.md.
Seven fix agents in parallel, disjoint file ownership (the W1-W4 dispatch
discipline: fixers never build, never commit, never touch another agent's
files), plus a lead integration pass.

## Wave composition (7 fix agents, file ownership)

| Agent | Ownership | Fixes delivered |
|---|---|---|
| W6-D1 | src/interactions/* + styles/interactions/* (+2 line-scope exceptions in components.css) | Escape collapses an expanded row + focus returns to the disclose button (R6-F1, the headline); overlay guard (open dialog/menu wins); tab-pill transition owns transform+opacity (fade restored, R5-F2); dead tab-pill geometry removed (R5-F1); chevron single-owner transition incl. color fade (R5-F3); will-change engagement-scoped in magnetic.ts (R5-F7); skeleton retry focus-ring radius (R5-F15); .menu transform-origin fallbacks agree 0% (R5-F8) |
| W6-D2 | src/themes/*, check-themes.ts, themes-gallery.ts, themes.html, tokens exemption docs | onAccent/accentHover gated (23rd pair) + 5 themes re-paired 4.87-5.24:1 (R3-F1); ghost-hover gated (24th pair) + 3 themes 3.08-3.10:1 (R3-F3); ::selection + surfaceAlt documented exemptions (R3-F4/F5); gallery activates through the switcher's single-owner path — both storages written, no boot revert (R3-F2); gallery copy honest re palette fidelity (R3-F7); gallery boot-error title h1; stale switcher comment (R4-F13) |
| W6-D3 | pages speech/home/snippets (+CSS) | snippet_mode = the engine's two real modes with honest labels + 'prefix' migration note (R4-F1); hotkey copy teaches the parsable grammar (R4-F5); mic_device control "Empty = system default" (R4-F4); home hero shows the configured hotkey via the engine fallback chain (R4-F9); dictation_enabled master toggle (R4-F6); quiet_speech_boost (R4-F8a); snippets textarea via the c.textarea library helper (R5-F4a); onboarding key documented GUI-local (R4-F10) |
| W6-D4 | pages cloud/dictionary/history/profiles/insights/privacy/about/playground (+CSS) | cloud Remote-engine section removed → one honest reserved note, TUI precedent (R4-F2); history Retention section with the engine's real clamps (R4-F7); dictionary_fuzzy with the engine's edit-distance-1 helper copy (R4-F8b); insights chart labels 12px (C1-F6); trash glyph alignment; about version hardcoded-by-design note (R4-F14) |
| W6-D5 | settings/* + components/* | CommitHandler contract: controls revert to the rolled-back store value on save failure, identity-guarded (R7-F1, headline); debounced "Saved" announcement (R6-F2); confirmed-state rollback target — a failed save can no longer be resurrected (R7-F3); storage-event cross-tab sync (R7-F5); 12 RANGES widened to the engine clamps (R4-F3); disclose labels row-specific "Details for <name>" (R6-F5); stale .is-open doc fixed (R5-F16) |
| W6-D6 | app.ts/shell.ts + base.css/components.css (+toolbar line-scope in 4 page CSS) | h1 page title on all 12 routes via idempotent promotion (R2-F1); toolbar CSS deduped to components.css shared block (R5-F5, the C3-F9 residual); dead .menu__icon/.menu__item--danger/is-open paths deleted (R5-F4b); forced-colors fallback (R5-F6); focus-ring radius parity for tabs/disclose/theme-trigger/brand (R6-F3); btn--danger:active dedup (R5-F10); tab-pill geometry ownership comments (R5-F1) |
| W6-D7 | README.md, gui/README.md, gui/CONVENTIONS.md, docs/design/WEB_GUI.md, docs/QUESTIONS.md | README rail truthful (11 tabs, honest exceptions); hotkey grammar documented; settings reference + 7 new key rows; mic troubleshooting matches the real control; gui/README settings-coverage table; CONVENTIONS: 24-pair gate, Escape contract, h1 convention, CSS ownership map; WEB_GUI.md §8 W5/W6 addendum |

## Lead integration (after the wave)

1. Landed the cross-agent schema seam: `mic_device` (String, ""),
   `dictation_enabled` (Bool, true), `quiet_speech_boost` (Bool, false) in
   settings/types.ts + defaults.ts; `snippet_mode` union `'whole' | 'contains'`
   (the engine's real modes); ENUMS updated.
2. Removed cleanup.ts's duplicate "Snippet mode" select (it still carried
   the lying whole|prefix options) — one owner: the Snippets page's
   "Expansion mode".
3. Activated the CommitHandler revert contract across pages: 31
   `void store.save(...)` / `void saveEngineKeys(...)` sites converted to
   `return ...` so trackSave() sees the promise (revert on rejection +
   the failure toast). 10 sites kept void — their chains carry `.catch()`
   settle-sync handlers (the page owns failures there by design).
4. Chevron endpoint normalized: the D1 rotation landed at 180° (chevron
   points LEFT when expanded — a backwards affordance); changed to the
   conventional 90° disclosure rotation (→ collapsed, ↓ expanded).
5. Fixed a W6-introduced regression: the "Expansion mode" select's verbose
   option labels (min-content sizing) blew the 360px layout on snippets
   (425px). Short labels + `.select__label { min-width: 0 }` (flex items
   refuse to shrink without it) — zero overflow verified on all 12 routes
   + gallery at 360px.
6. `npm run verify` green: tsc strict + build + **20/20 themes on the
   24-pair contrast gate** (13 text + 11 non-text pairs).

## Live verification (headless Chromium, post-integration)

- 12 routes + themes.html: render, zero console errors/page
  errors/unhandled rejections (fresh + hard-reloaded).
- Escape on an expanded history row: collapses, `aria-expanded=false`,
  focus returns to the disclose button.
- Chevron computed transform at 90° when expanded.
- Theme switch (app menu): applied + persisted; reload survives; the
  gallery activate writes BOTH `lwf-gui-theme` and the settings-store
  `gui_theme`; app boot honors the gallery pick (tech-innovation
  survived an index.html boot).
- "Saved" toast (role=status) opens on toggle (debounced); failure toast
  path preserved (unhandledrejection).
- Speech page shows "Microphone device" + "Boost quiet speech"; Home
  shows "Dictation enabled"; Snippets shows "Expansion mode"
  (Whole words / Contains); Cleanup no longer shows a snippet-mode row.
- 360px viewport: scrollWidth 360 on every route (post-cache hard reload;
  mid-transition measurements can transiently read wider — settle 1.8s).
- Screenshots: download/gui-shots/w6-{home-master,snippets-mode,
  history-expanded}.png.

## Deliberate residuals (documented, unchanged from W5-REVIEW)

PERF-1 eager modules (accepted with measurements), C3-F9 non-toolbar
residuals (no-match lines, table-layout copies, dialog chrome dedup),
R5-F11 token drift tails, R5-F13 dictionary clipping rules in history.css,
R7-F2 mock non-atomicity (browser-demo only), R7-F6 profiles without
search (by design), R6-F4 automatic tablist activation (documented),
gallery no-JS fallback stays a message (documented decision).
