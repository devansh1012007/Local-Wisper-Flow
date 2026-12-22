# WEB GUI W4 (Wave D) — fix record

Date: 2026-12-22 · Branch: `linux/ubuntu-24.04` · follows W3-REVIEW.md.
Seven fix agents in parallel, disjoint file ownership (the same dispatch
rule as W1/W2; fixers never build and never touch another agent's files),
working from the consolidated review record. Doc fixes landed as D7.

## Wave composition (7 fix agents, file ownership)

| Agent | Ownership | Fixes delivered |
|---|---|---|
| W4-D1 | src/interactions/* + styles/interactions/* | tab-pill Y preservation across transform collisions + moveTabPill unexported; expand focus race closed (synchronous inert removal) + the disclosure button as the aria-expanded carrier; skeleton retry magnet wired; stage-focus document-level Escape; reveal per-element threshold + in-viewport instant reveal |
| W4-D2 | src/components/* + styles/components.css | table disclosure button + row semantics restored (tr keeps role=row); row__label-text span (badge word out of the accessible name); ControlOptions.ariaLabel everywhere; th 12px; section spacing 32px; --c-border consumption; .btn--danger in the library via --c-on-err; menu.ts deleted; empty th aria-hidden; c.textarea added |
| W4-D3 | src/themes/* + themes-gallery + gallery styles | onErr + border tokens in all 20 themes + the validator pairs; paper-white accent 3.96→5.14:1; switcher rewritten as a single owner over origin-menu + a gui_theme store mirror; gallery aria-labels + boot fallback + 360px fit |
| W4-D4 | engine pages (speech, cloud, about) + settings | speech 16→19 keys (Feedback: sound_enabled/sound_volume · Paste delay: inject_delay_ms); cloud +Remote engine section 5→7 keys (use_remote/remote_endpoint); rollback identity guard; offEvent additive; RANGES + the gui_theme enum; de-jargon pass; about-page playground button |
| W4-D5 | list pages (history, dictionary, snippets, profiles, insights, playground) + shared.ts | A1 shim deletions (−162 lines); dictionary/snippets/profiles ellipsis; shared.ts fmtTime + clipTextCell; snippets debounce guard; label/glyph unification; search aria-labels; profiles select labels; chart data in the aria-label; playground heading fix + nav:false; hotkey chip clamp |
| W4-D6 | shell (app, shell, router) + topbar/home styles | responsive topbar (<900px More menu, <620px stacked); skip link; roving tabindex; status role=status; save-failure toast; router dead exports removed; home.css clamps + the PERF-2 decision |
| W4-D7 | docs | CONVENTIONS file map + Git-section truth + the table-expand contract line; README layout section; W3-REVIEW.md + W4-FIXES.md (this set); the PROGRESS.md row |

## Finding → fix coverage

| Review finding | Fixed by |
|---|---|
| C2-A1 BLOCKER shim race (snippets/profiles unexpandable) | D5 (shims deleted, −162 lines) + D1 (carrier contract) |
| C1-F1 / C3-F1 btn--danger 3.49–4.42:1 on 11/20 + CI gap | D2 (library pairing via --c-on-err) + D3 (onErr token in all 20 themes; the validator now checks the pair, closing the gate gap) |
| C1-F2 control borders 1.21–1.26:1 on light themes | D3 (border tokens + validator pairs) + D2 (--c-border consumption) |
| C2-A2 / C4-3 row semantics + expand focus race | D1 (synchronous inert removal, disclose-button carrier) + D2 (real .tbl__disclose button, tr keeps role=row) |
| C2-A3 / C4-2 theme menu double-step + double-drive | D3 (switcher rewrite: single-owner over origin-menu) |
| C2-A4 paper-white ghost hover 3.96:1 | D3 (accent re-paired, 3.96→5.14:1) |
| C4-1 tab-pill vertical clip | D1 (Y preservation + moveTabPill unexport) |
| C5-1 dictionary 2380px cell | D5 (ellipsis) |
| C5-2 360px topbar overflow + 0px tabnav | D6 (responsive topbar) + D3 (gallery 360px fit) |
| C2-A5 / C3-F2 badge leak into accessible names | D2 (row__label-text span) |
| C2-A6 silent status · A11 silent rollbacks | D6 (role=status + save-failure toast) + D4 (rollback identity guard, C3-F3) |
| C2-A7 unnamed selects · A8 gallery buttons · A12 chart data · A14 empty columnheader | D5 (profiles select labels · chart data in aria-label) · D3 (gallery aria-labels) · D2 (empty th aria-hidden) |
| C2-A9 skip link · A10 roving tabindex | D6 |
| C1-F3 gallery blank without JS · C5-6 gallery 8px overflow | D3 (boot fallback + 360px fit) |
| C1-F4 playground headings · C7-6 playground unreachable | D5 (heading + nav:false) + D4 (about-page playground button) |
| C1-F5 th 11px · F7 section 20px | D2 (th 12px, section 32px) |
| C1-F10 / C5-3 hotkey chip + topbar overflow affordances | D6 + D5 (clamp) |
| C5-5 no numeric range validation | D4 (RANGES + gui_theme enum in defaults) |
| C7-1/2/3 coverage gaps (sound_*, inject_delay, remote keys) | D4 (speech 16→19, cloud 5→7) |
| C7-5 gui_theme dual source | D3 (switcher store mirror, single source) |
| C7-7 / C3-F6 dead exports | D6 (router) · C3-F5 menu.ts → D2 (deleted) |
| C3-F7 snippets debounce · C3-F8 fmtTime dup · C3-F2 leak | D5 (stale-guard, shared.ts helpers) |
| C3-F4 offEvent tombstone | D4 (offEvent made additive) |
| C7-8 / C7-9 / C7-18 docs drift | D7 (CONVENTIONS map, Git-section truth, table-expand contract line) |
| C7-10..17 jargon, labels/glyphs, tokens | D4 (de-jargon) + D5 (label/glyph unification) + D2/D3 (token pass) |

Deliberate residuals (none blocking; see W3-REVIEW.md disposition):
PERF-1 eager page modules accepted with measurements (42 modules /
298KB / DCL 47ms), PERF-2 settled by the D6 decision, C1-F6 chart label
size, C1-F8/F9 POLISH affordances, C3-F9 toolbar dedup, assorted NIT
tails (C3-F10..F15, C2-A13).

## Integration (lead, after the wave)

1. `tsc` clean on the merged tree (fixers are forbidden to build).
2. `npm run themes:check` — the validator now checks 22 pairs per theme
   (was 20), including the new onErr + border pairs; 20/20 themes pass.
3. `dist/` rebuilt from the merged tree.
4. Live verification of the fixed behaviors (headless Chromium): snippets
   + profiles rows expand through the real disclosure button with
   aria-expanded on it (A1/A2), arrow keys single-step the theme menu
   (A3), paper-white ghost hover ≥4.5:1 (A4), tab pill holds its Y under
   transform collisions (C4-1), first focus after expand lands on the
   live page (C4-3), dictionary long text clips (C5-1), 360px shows the
   responsive topbar with no overflow (C5-2/C5-6), skip link + roving
   tabindex walk the topbar (A9/A10), save failure announces (A11), the
   speech page shows 19 keys + cloud 7 (C7-1..3), zero console errors.

## Lead integration addendum (post-wave, same day)

- Removed the stale `.btn--danger` rule from `gui/styles/pages/history.css`
  (the library rule with `--c-on-err` now owns it; the old page rule would
  have won by cascade order).
- 360px polish beyond D6: list-page toolbars wrap
  (`__actions { flex-wrap: wrap }` + `input { max-width: 100% }` in
  history.css/dictionary.css) and `.page-root` gutters tighten below
  620px (base.css media query) — every page measures 0px horizontal
  overflow at 360px (verified: home/speech/history/dictionary).
- CI: `.github/workflows/gui.yml` initially shipped with a top-level
  `timeout-minutes` — not a valid workflow-level key; Actions rejected
  the file at startup (zero jobs, instant red, runs 51001173503 /
  51029027096). Removed the root key (job keeps its 8-minute timeout);
  first green run 51029428216 (23s). Root cause + rule documented as a
  NOTE in the workflow file.
- Final full-app smoke: 12 routes walked, zero console/page errors;
  `npm run verify` green (tsc strict + build + 20/20 themes on the
  22-pair contrast gate).
- PR #17 (linux/ubuntu-24.04 → main) opened for the whole web-GUI line;
  persistence snapshot: download/local-wisperflow-webgui-20261222.tar.gz
  (working-copy backup; GitHub is the system of record).
