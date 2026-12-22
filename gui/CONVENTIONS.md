# GUI conventions — read before touching anything in `gui/`

The new Windows GUI is a local-first web front-end: TypeScript + CSS + HTML,
**zero runtime dependencies**, compiled by `tsc` only (no bundler, no
framework). Hosted by WebView2 in the Windows app; runs in any browser for
development. The old Dear ImGui tree (`src/ui/`) is frozen (QUESTIONS #12) and
is NOT touched by this effort.

## Hard rules

1. **No external packages.** Only the TypeScript compiler as a devDependency.
   No React, no jQuery, no icon fonts, no web fonts. Icons are inline SVG
   strings in `src/components/icons.ts`. Fonts are the Windows system stack
   with graceful fallbacks.
2. **Themes differ by COLOR ONLY.** Every theme supplies the same token set
   (see `src/themes/types.ts`); layout, spacing, radii, motion and components
   are identical across themes. No theme may add a selector or a component.
3. **Contrast is law** (carried over from `docs/design/DESIGN.md` AC-G1):
   text pairs >= 4.5:1; meaningful non-text (accent, focus ring, status
   colors, err fill) >= 3:1 against their actual background. `npm run
   themes:check` enforces it in CI and fails the build on violation — the
   validator gates 24 pairs per theme (`src/themes/validate.ts`, including
   `onAccent` on `accentHover` and the ghost-hover accent-on-accentSoft
   pair); `::selection` and `surfaceAlt` are documented exemptions
   (washes that never carry state alone).
4. **Reduced motion is law.** Every animation lives in a `@media
   (prefers-reduced-motion: no-preference)` guard or is disabled by the
   global reduce block in `styles/base.css`. Interaction code checks
   `motionOkay()` from `src/interactions/motion.ts` before animating.
5. **Status = 8px square + word.** Color never carries state alone; every
   status also has a word (carried over from the Hairline spec).
6. **No telemetry, no network.** The front-end never fetches. All data comes
   through the `HostBridge` (`src/settings/types.ts`): `MockHost`
   (localStorage + demo data) in the browser, `WebView2Host` in the app.
7. **English only** in UI copy. Sentence case, verb-first labels.
8. **Strict TypeScript.** `strict` + `noUncheckedIndexedAccess` are on; no
   `any`, no `as unknown as`, no non-null `!` except after a guard comment.
   `npm run verify` must pass before every commit.

## File map (who owns what)

```
gui/
  index.html            app shell (top strip + page root) — entry: dist/app.js
  themes.html           theme gallery: all 20 theme drafts — entry: dist/themes-gallery.js
  styles/
    tokens.css          all non-color design tokens + the :default theme colors
    base.css            reset, typography, layout, reduced-motion policy
    components.css      component styles (BEM: .btn, .btn--primary, .row …)
    interactions.css    aggregator — imports the nine interaction modules
    interactions/       one CSS module per interaction (9 files): magnetic,
                        tab-pill, skeleton, origin-menu, expand,
                        crossfade-icon, rubber-band, reveal-mask,
                        stage-focus
    pages.css           aggregator — imports the per-page modules
    pages/              one CSS module per page (13 files: about, cleanup,
                        cloud, dictionary, gallery, history, home,
                        insights, playground, privacy, profiles,
                        snippets, speech)
  src/
    app.ts              entry: bootstrap + router wiring (owner: shell agent)
    themes-gallery.ts   entry: gallery bootstrap (owner: gallery agent)
    router.ts           hash router (owner: shell agent)
    shell.ts            top strip, status word, page chrome (owner: shell agent)
    themes/       types · definitions (20) · registry · validate (the
                  24-pair contrast gate) · switcher
    interactions/ motion · magnetic · tab-pill · skeleton · origin-menu ·
                  expand (Escape collapses + focus returns to the toggle) ·
                  crossfade-icon · rubber-band · reveal-mask ·
                  stage-focus · index (initAll)
    components/  types (frozen API) · icons (24 SVG) · button · controls ·
                  table · badge · index (export const c)
    settings/    types (HostBridge + protocol) · defaults · host-mock ·
                  host-webview · store · events
    pages/*.ts          one module per page + shared.ts (cross-page
                        helpers — pages never import each other),
                        registered in pages/index.ts. Settings key
                        coverage: speech 21 (incl. mic_device +
                        quiet_speech_boost) · cloud 5 (remote-engine keys
                        reserved) · cleanup 7 · history retention 3 ·
                        dictionary 1 (dictionary_fuzzy) · privacy 2 ·
                        home exposes dictation_enabled
    check-themes.ts     CI entry: validates every theme, exits 1 on violation
```

## DOM conventions

- Interactions attach through **data attributes**, never by guessing:
  `data-magnetic`, `data-skeleton`, `data-menu`, `data-expand`,
  `data-icon-swap`, `data-reveal`. Init functions take a root element
  (default `document`) so they can be re-run after page renders:
  `initAll(root)` from `interactions/index.ts` after every route render.
- Table-expand markup contract: an expandable TABLE row carries a real
  disclosure button (`.tbl__disclose`) in its last cell; `aria-expanded`
  lives on that button (expand.ts manages it) — the `tr` keeps its
  native row semantics. Ledger rows keep the row-as-button pattern. On
  either surface, **Escape collapses an expanded row and returns focus
  to the toggle** (the disclose button, or the row itself on ledger
  rows) — expand.ts owns the handler.
- Headings: every app route renders exactly ONE `h1` — its page title
  element. Section and dialog headings below it stay `h2`/`h3`. (The
  standalone gallery page, themes.html, keeps its own `h1`.)
- CSS custom properties: colors are `--c-*` (theme-owned, only overridden by
  a theme), everything else is `--*` (app-owned). Components never hardcode
  hex values.
- Focus policy: visible 2px `var(--c-focus)` ring via `:focus-visible`; focus
  order matches DOM order; dialogs trap focus (`stage-focus.ts`).
- Class naming: BEM (`block__element--modifier`); state classes are
  `is-*` (`is-active`, `is-revealed`, `is-open`); JS hooks are `js-*` only
  for query targets that are not data attributes.

## CSS ownership

- `tokens.css` owns every non-color token; theme colors are the `--c-*`
  set (rule 2) — components never hardcode hex values.
- `components.css` owns shared component styles, including the shared
  list-toolbar scaffold (`.toolbar` / `.toolbar__actions` /
  `.toolbar__count`, the no-match line); page CSS keeps only its deltas
  (margins, placement, per-page tables).
- Tab-pill split: `pages/home.css` owns the pill's vertical placement in
  the topbar (top: 50% + the centering translateY + height);
  `interactions/tab-pill.css` owns the base measure width, the glide
  transform and the transition list — which carries BOTH channels
  (transform + the opacity reveal fade). One placement owner, one motion
  owner — no equal-specificity ties between them.
- `base.css` owns the global `:focus-visible` ring, the reduced-motion
  flatten and the `forced-colors` fallback block (Windows High
  Contrast). Component-level focus-ring radius refinements extend —
  never replace — the global ring (tabs, disclose buttons, the theme
  trigger and the brand included).

## The nine micro-interactions (the UX brief)

All nine are implemented in `src/interactions/`, one file each, each with a
reduced-motion twin that jumps to the end state, each demoable on the
Playground page:

1. **magnetic** — buttons/pills translate toward the cursor while it is
   within a proximity radius, spring back on leave. Never moves the element
   it would cover; max displacement ~6px; disabled while a menu is open.
2. **tab-pill** — the active-tab indicator is ONE element that glides
   (transform: translate/scale, never width/left) between tabs.
3. **skeleton** — loading state shaped EXACTLY like the final content; when
   data arrives, skeleton fades out while content fades in at identical
   geometry (no layout shift, no pop).
4. **origin-menu** — every menu/dropdown records the pointer origin and
   scales+fades in from that exact point (`--origin-x/--origin-y`).
5. **expand** — a list row expands IN PLACE to reveal its detail (the same
   element grows; height animates, neighbors shift, no navigation).
6. **crossfade-icon** — icon state changes crossfade both layers with a
   2px blur pulse between states (mic idle → listening → done).
7. **rubber-band** — scrollables resist at the edge: dragging past top or
   bottom stretches (0.35x), releasing snaps back with an ease-out spring.
8. **reveal-mask** — sections reveal on entry through a mask sweep
   (mask-image gradient), never an opacity pop.
9. **stage-focus** — opening a dialog/menu stages focus: background layers
   dim + 2px blur, the staged layer keeps full contrast, focus is trapped
   until dismissed.

## Git

Commit messages: `gui(<area>): <what>` (areas: theme, interactions,
components, pages, shell, ci, docs). Sign every commit
(`--signoff`), author `devansh1012007`. Never commit `node_modules`.
`dist/` is committed for run-without-build convenience; CI runs `npm
run verify` (typecheck + build + contrast gate) and uploads the
artifact; dist freshness is trust-based (PRs never carry dist changes
back).
