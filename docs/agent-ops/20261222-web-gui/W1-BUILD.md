# WEB GUI W1 (Wave A) — build + integration record

Date: 2026-12-22 · Branch: `linux/ubuntu-24.04` · Task: complete redesign of the
Windows GUI as a web front-end (HTML/CSS/TS), replacing Dear ImGui (QUESTIONS #12/#13).

## Wave composition (7 agents, parallel, disjoint file ownership)

| Agent | Scope | Files | Lines |
|---|---|---|---|
| W1-A1 | theme engine + 20 themes + WCAG validator | themes/{definitions,registry,validate,switcher}.ts, check-themes.ts | 1,282 |
| W1-A2 | magnetic, tab pill glide, rubber band | interactions/{magnetic,tab-pill,rubber-band}.ts + css | 720 |
| W1-A3 | skeleton handoff, origin menus, reveal mask | interactions/{skeleton,origin-menu,reveal-mask}.ts + css | 814 |
| W1-A4 | expand same element, crossfade icon, stage focus | interactions/{expand,crossfade-icon,stage-focus}.ts + css | 824 |
| W1-A5 | component library (hairline system) + 24 icons | components/* + components.css | 1,422 |
| W1-A6 | host bridge (mock + WebView2) + settings store | settings/{defaults,host-mock,host-webview,store,events}.ts | 742 |
| W1-A7 | app shell, 12 pages, bootstrap | shell.ts, app.ts, pages/*, home.css | 1,082 |

Integration (lead): 4 strict-mode fixes (HTMLElement guards for `dataset`,
`appendChild` for Node, `requireWebview()` for hoisted-closure narrowing),
`"type": "module"` in package.json. `tsc` clean; `node dist/check-themes.js`
green: **20/20 themes pass** the contrast policy (worst text 4.68:1, worst
non-text 3.31:1).

## Runtime verification (headless Chromium via agent-browser)

- App boots with zero console/page errors; all 12 hash routes render.
- Theme engine: live switch (slate-noir → ocean-depths → midnight-galaxy)
  applies exact palettes (bg computed #1a2332 = the uploaded Ocean Depths navy);
  origin-aware theme menu opens (`body.menu-open`), aria-expanded on trigger.
- Tab pill: positioned under the active tab (x 280/280), `.is-ready`,
  opacity 1; hidden when the route has no nav tab (playground) — correct.
- Skeleton handoff: Home stats load via the one-shot stats event (24/1273/11).
- Expand in place: aria-expanded true, detail height animates to auto.
- Stage focus: dialog opens (`body.is-staged`, topbar `inert`), Escape
  closes, focus trap + scrim present.
- Settings persistence: keyboard Space on the Privacy "Log transcripts"
  switch → `store.save` → mock host → `localStorage['lwf-gui-settings']`
  carries `debug_log_transcripts: true`. Rollback + optimistic merge per
  store contract.
- Screenshots: download/gui-shots/w1-home.png (slate-noir),
  w1-home-ocean.png, w1-home-galaxy.png, w1-privacy-sunset.png (light).

## Findings carried to the review/fix wave (W2)

1. [a11y] Toggles render with EMPTY accessible names — the row label is not
   wired to the control (needs aria-labelledby from `row()`; for/id wiring
   does not apply to div-based switches). Found live in the headless run.
2. [a11y] Menu items in the theme switcher expose name+blurb as one string;
   consider `aria-label` = theme name only.
3. [ux] Playground dialog host stays in the DOM after close (in-page host —
   acceptable per stage-focus contract, but the demo could reuse it).
4. [css] `page-root` is not a scroll container (document scrolls), so
   `[data-rubber]` on it is a safe no-op — either make the page root the
   scroller (height calc + overflow-y auto) or drop the attribute there and
   keep rubber bands for inner lists.
5. [css] Ghost-button hover scale(1.02) is overridden while a magnet is
   engaged (inline transform beats stylesheet) — compose scale into the
   JS transform if simultaneous effect is wanted.
6. [node] check-themes requires Node >= 22.7 without "type": "module";
   now set, so plain `node dist/check-themes.js` is warning-free.

## Contracts frozen (do not break in W2)

- `components/types.ts` Components interface; `interactions/index.ts` attach
  contract; `settings/store.ts` Store shape; `themes/registry.ts` exports.
- CSS aggregator files (interactions.css, pages.css) are lead-owned; module
  CSS files belong to their agents.
- origin-menu owns `.menu` display/position; components.css owns only the
  visual chrome of menus (no display/position/animation rules there).
