# WEB GUI — the Windows GUI on HTML/CSS/TS

Status: **Waves A+B landed (2026-12-22)** · Branch: `linux/ubuntu-24.04` ·
Supersedes nothing (the Dear ImGui tree stays frozen — QUESTIONS #12).
A post-PR-17 review + fix wave followed — see §8.

This is the architecture record for the redesigned Windows GUI: a local-first
web front-end that replaces Dear ImGui. It runs in any browser today and is
built to be hosted by **WebView2** inside the Windows app.

## 1. Why a web front-end

- The ImGui tree cannot compile at HEAD (KINK-10 inventory: it consumes core
  APIs the Ubuntu port reworked). Reviving it is real Windows product work
  (QUESTIONS #12); the web GUI unblocks the UX line now, on any machine.
- The UX brief (20 color themes, 9 micro-interactions) is native territory
  for CSS; ImGui would need each effect hand-rolled per frame.
- The product stays local-first: the front-end makes **zero network calls**.
  All data flows through a HostBridge (`gui/src/settings/types.ts`).

## 2. Layout

```
gui/
  index.html     app shell            → dist/app.js         (entry)
  themes.html    20-theme gallery     → dist/themes-gallery.js (entry)
  styles/        tokens.css (tokens) · base.css · components.css
                 interactions.css (aggregator → interactions/*.css)
                 pages.css (aggregator → pages/*.css)
  src/
    app.ts shell.ts router.ts
    themes/       definitions (20) · registry · validate (WCAG) · switcher
    interactions/ motion · magnetic · tab-pill · skeleton · origin-menu ·
                  expand · crossfade-icon · rubber-band · reveal-mask ·
                  stage-focus · index (initAll)
    components/  types (frozen API) · icons (24 SVG) · button · controls ·
                  table · badge · index (export const c)
    settings/    types (HostBridge + protocol) · defaults · host-mock ·
                  host-webview · store · events
    pages/       12 pages + index (registerAllPages)
  dist/          committed tsc output — the app runs without a build
```

Zero runtime dependencies; `typescript` is the only devDependency.
`npm run verify` = typecheck + build + theme contrast gate (CI runs it on
every `gui/**` change via `.github/workflows/gui.yml`).

## 3. The theme system (color-only, contrast-gated)

- 20 themes as **data** (`themes/definitions.ts`), each supplying the same
  token set (`--c-*`). Layout/motion/spacing tokens are app-owned and never
  vary per theme — themes differ by COLOR ONLY, per the brief.
- The four uploaded palettes (Ocean Depths, Sunset Boulevard, Modern
  Minimalist, Midnight Galaxy) set the theme identities; Ocean Depths and
  Midnight Galaxy carry their hexes exactly, while Sunset Boulevard and
  Modern Minimalist needed lightness adjustments to pass the contrast
  gate — every nudge is recorded in each theme's `origin` string.
- `themes/validate.ts` gates 24 pairs per theme: text-family pairs
  (text/muted/ok/warn/err vs bg and surface; onAccent vs accent and
  accentHover; onErr vs errFill) ≥ 4.5:1; non-text pairs (accent,
  accentHover, errFill, border vs bg and surface; focus follows accent;
  ghost-hover = accent on accentSoft) ≥ 3:1. Documented exemptions:
  `::selection` and `surfaceAlt`, plus the scrim/hairline/accentSoft
  washes — none of them carries state alone. The gate runs in CI
  (`npm run themes:check`) and fails the build.
- The gallery (`themes.html`) is the draft showcase: every theme rendered as
  a live mini-preview with its own scoped tokens + swatches + real ratios.
  "Use this theme" persists through the settings store (`gui_theme`) as
  well, so a gallery pick survives the next app boot.

## 4. The nine micro-interactions

All in `src/interactions/`, one module each, data-attribute attached,
re-attached by `initAll(root)` after every route render, reduced-motion
flattened, WeakSet-idempotent, no listener leaks:

| # | Interaction | Attach |
|---|---|---|
| 1 | Magnetic buttons | `[data-magnetic]` |
| 2 | Tab pill glide | `.tabnav` + `[data-tab]` |
| 3 | Skeleton handoff | `skeletonHandoff()` + `[data-skeleton]` |
| 4 | Origin-aware menu | `[data-menu]` + `.menu` panel |
| 5 | Expand the same element | `[data-expand]` + `.row__detail` (ledger child OR sibling `tr.row-detail`) |
| 6 | Crossfade icon with blur | `[data-icon-swap]` + `setIconState()` |
| 7 | Rubber band past the edge | `[data-rubber]` (inner scrollers; the document scrolls) |
| 8 | Reveal with mask | `[data-reveal]` |
| 9 | Stage the focus | `openDialog()`/`closeDialog()` on `[data-dialog]` |

## 5. Host bridge (the WebView2 contract)

`HostBridge` (settings/types.ts) is the only data path:
- **MockHost** (browser): localStorage-backed settings + clearly-demo lists,
  40–80ms honest async; the shell badges "Browser demo".
- **WebView2Host** (Windows): JSON messages over
  `window.chrome.webview.postMessage` — requests `{id, cmd, patch?, limit?}`,
  responses `{id, ok, result|error}`, host pushes `{event}`. 10s timeout,
  runtime-validated payloads, keys additive-only (unknown keys dropped,
  matching `SettingsStore::BuildSchema` semantics).
- List mutations (dictionary/snippets/profiles edits) are session-only this
  wave; persistence arrives with the host-side implementation (the C++ side
  implements the same commands; the front-end needs no change).

## 6. Windows hosting path (follow-up, out of scope for A+B)

1. Add a WebView2 window to the app (the frozen ImGui tree is the
   alternative, not a dependency — a minimal host only needs the bridge).
2. Serve `gui/dist` + `styles` via WebView2 virtual host mapping.
3. Implement the C++ side of the JSON protocol over the same
   `SettingsStore` the TUI uses.
4. Ship `gui/` as build inputs; the release pipeline packs `dist/` + styles.

## 7. Records

- Wave A (build + integration): `docs/agent-ops/20261222-web-gui/W1-BUILD.md`
- Wave B (pages, gallery, CI, fixes): `docs/agent-ops/20261222-web-gui/W2-PAGES.md`
- W5 review (7 reviewers) + W6 fix wave: `docs/agent-ops/20261222-web-gui/`
  (W5-R{1..7}.md, consolidated in W5-REVIEW.md)
- Screenshots: `download/gui-shots/` (repo-external working copies)

## 8. W5 review + W6 fix addendum (post-PR-17)

After PR #17, a seven-reviewer bug hunt (W5-R1…W5-R7; 0 blockers,
10 major/medium-class, 20 minor-class findings) was consolidated in
`docs/agent-ops/20261222-web-gui/W5-REVIEW.md`; a seven-agent fix wave
(W6, same dispatch rules) landed the findings. Headlines:

- **Contrast pairs**: the validator now gates 24 pairs per theme — the
  previously ungated onAccent-on-accentHover text pair (≥4.5:1) and
  the ghost-hover accent-on-accentSoft pair (≥3:1) are in the CI gate;
  `::selection` and `surfaceAlt` are documented exemptions.
- **Gallery persistence**: "Use this theme" now persists through the
  settings store too — no silent revert at the next app boot.
- **Settings truth**: `snippet_mode` offers the engine's two real modes
  (Whole / Contains — `prefix` was never an engine value); Speech gained
  `mic_device` ("empty = system default") and `quiet_speech_boost`;
  Home exposes the `dictation_enabled` master toggle and shows the
  actual configured hotkey; History gained a Retention section
  (`keep_raw_in_history`, `history_max_entries`, `history_max_age_days`);
  Dictionary gained `dictionary_fuzzy`; the remote-engine keys are
  reserved (the engine never instantiates the gRPC provider — the same
  stance as the TUI).
- **Keyboard/a11y**: Escape collapses an expanded table row and returns
  focus to the disclose button; app page titles are h1; focus-ring
  radius refinements; a `forced-colors` fallback landed.
- **CSS hygiene**: the toolbar scaffold was deduped into a shared block,
  dead menu CSS was removed, and the tab-pill geometry/transform
  ownership is documented (CONVENTIONS.md "CSS ownership").

All fixes above are the W6 wave's landing set; deliberate residuals are
listed in W5-REVIEW.md.
