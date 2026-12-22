# WEB GUI — the Windows GUI on HTML/CSS/TS

Status: **Waves A+B landed (2026-12-22)** · Branch: `linux/ubuntu-24.04` ·
Supersedes nothing (the Dear ImGui tree stays frozen — QUESTIONS #12).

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
                  table · badge · menu · index (export const c)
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
- Four uploaded palettes honored verbatim as identities (Ocean Depths,
  Sunset Boulevard, Modern Minimalist, Midnight Galaxy); lightness nudges
  for WCAG compliance are recorded in each theme's `origin` string.
- `themes/validate.ts` enforces: text/muted/status words ≥ 4.5:1 on bg and
  surface; accent/accentHover/errFill ≥ 3:1; onAccent vs accent ≥ 4.5:1.
  The gate runs in CI (`npm run themes:check`) and fails the build.
- The gallery (`themes.html`) is the draft showcase: every theme rendered as
  a live mini-preview with its own scoped tokens + swatches + real ratios.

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
- Screenshots: `download/gui-shots/` (repo-external working copies)
