# WEB GUI W3 (Wave C) — consolidated review record

Date: 2026-12-22 · Branch: `linux/ubuntu-24.04` · follows W2-PAGES.md.
Seven review agents (W3-C1…W3-C7) audited the W1+W2 tree in parallel,
one perspective each. This file consolidates their reports into the single
record the W4 fix wave (W4-FIXES.md) was dispatched from.

Wave totals (summed from the seven reports): **1 BLOCKER · 10 MAJOR ·
31 MINOR · 28 NIT** — plus 3 POLISH items and 2 findings resolved as
intentional no-change (A15, C7-4); the triage rounded the tails to
~30 MINOR / ~25 NIT. Eleven raw MAJORs were filed; C3-F1 independently
restates C1-F1 (btn--danger + the CI gate gap) and is counted once.

## Reviewer summary

| Reviewer | Scope | Findings by severity | Verdict |
|---|---|---|---|
| W3-C1 | Visual/design: contrast law, typography, spacing, gallery rendering | 10: MAJOR 2 · MINOR 1 · NIT 4 · POLISH 3 | 26 assertion-backed passes (overflow, no filled cards, status squares, typography, gallery alignment, 5-theme rendering, one-accent rule); the only contrast-law breaks are btn--danger + control borders — and they exposed a CI gate gap |
| W3-C2 | Accessibility: keyboard + screen-reader semantics, per-page keyboard walk | 15: BLOCKER 1 · MAJOR 3 · MINOR 8 · NIT 2 (+A15 resolved no-change) | 11/13 pages pass the keyboard walk; snippets + profiles fail on the shim race (A1) — the same shims C3 verified deletable |
| W3-C3 | Code quality: strict TS, dead code, duplication, W2 follow-ups | 15: MAJOR 1 (dup of C1-F1) · MINOR 8 · NIT 6 | No blockers; zero `any` / non-null `!` / suppressions tree-wide; every W2 open item verified (statuses below) |
| W3-C4 | Interactions: the nine modules under stress | 8: MAJOR 3 · NIT 5 | The modules themselves are solid — all three MAJORs are integration collisions (pill transform clobber, switcher double-drive, expand focus race), not module defects; all reduced-motion guards present; initAll double-run safe |
| W3-C5 | Edge cases: long/hostile input, quota, abuse | 6: MAJOR 2 · MINOR 3 · NIT 1 | Long-text + 360px layouts break; everything hostile the reviewer threw at it failed to break it (could-not-break list below) |
| W3-C6 | Performance: listener growth, route cost, boot, micro-measurements | 4: MINOR 1 · NIT 3 | No MAJOR, no leaks: live nodes constant, heap flat, route switches ≤2 vsync |
| W3-C7 | Consistency: helpers vs defaults, key coverage, copy, docs | 18: MINOR 10 · NIT 7 (+C7-4 resolved intentional) | Zero helper-number mismatches (37 defaults verified 3 ways); theme completeness + nav PASS; docs drift confirmed |

## Key findings (condensed, one line each, ids preserved)

### W3-C1 — visual/design

- C1-F1 MAJOR — `.btn--danger` (err-fill bg + white text) measures
  3.49–4.42:1 on 11/20 themes, and the contrast gate never checks this
  pair (CI gap).
- C1-F2 MAJOR — control borders measure 1.21–1.26:1 on light themes
  (meaningful non-text must be ≥3:1).
- C1-F3 MINOR — theme gallery renders blank when JS fails (no static
  fallback).
- C1-F4 NIT — duplicate playground headings (page h1 + demo heading).
- C1-F5 NIT — `th` set at 11px (under the 12px floor).
- C1-F6 NIT — chart axis labels at 10px.
- C1-F7 NIT — section spacing 20px where the spec says 32px.
- C1-F8 POLISH — history offers no positive action (delete-only surface).
- C1-F9 POLISH — gallery preview text too small to judge a theme by.
- C1-F10 POLISH — topbar has no overflow affordance when nav wraps.

### W3-C2 — accessibility

- C2-A1 BLOCKER — snippets + profiles rows are unexpandable: the W2
  self-retiring shims race expand.ts and lose, leaving both dead.
- C2-A2 MAJOR — expandable `tr` carries role=button + tabindex, which
  destroys table semantics for assistive tech.
- C2-A3 MAJOR — theme menu arrow keys double-step (switcher + origin-menu
  both handle them).
- C2-A4 MAJOR — paper-white ghost-button hover 3.96:1 (text under 4.5:1).
- C2-A5 MINOR — the status-badge word leaks into the control's accessible
  name ("Log transcripts Not logged").
- C2-A6 MINOR — status changes are not announced (no live region).
- C2-A7 MINOR — profiles dialog selects are unnamed ("select, combobox").
- C2-A8 MINOR — 20 identical gallery buttons ("button, Activate"), no
  per-card label.
- C2-A9 MINOR — no skip link over the topbar nav.
- C2-A10 MINOR — no roving tabindex in the topbar nav.
- C2-A11 MINOR — save rollbacks are silent (control snaps back, nothing
  announced).
- C2-A12 MINOR — insights chart has no data alternative for AT.
- C2-A13 NIT — placeholder-only names in some list rows.
- C2-A14 NIT — empty columnheader cell in the expand-table header row.
- C2-A15 NIT — slider units — resolved as no-change (units live in the
  label copy by design).

### W3-C3 — code quality

- C3-F1 MAJOR — btn--danger contrast + the CI gate gap (independent
  restatement of C1-F1).
- C3-F2 MINOR — badge leak into accessible names (same defect as A5,
  from the code side: the row label needs a text-only span).
- C3-F3 MINOR — rollback race: an in-flight save can clobber a newer
  edit's rollback.
- C3-F4 MINOR — offEvent tombstone pattern (unnecessary complexity).
- C3-F5 MINOR — dead `menu.ts` (superseded by origin-menu).
- C3-F6 MINOR — dead router exports.
- C3-F7 MINOR — snippets debounce lacks a stale-guard.
- C3-F8 MINOR — fmtTime duplicated across pages.
- C3-F9 MINOR — toolbar scaffold duplicated 4×.
- C3-F10 NIT — one route-away listener cleanup missing.
- C3-F11 NIT — an open menu survives a route change (hashchange).
- C3-F12 NIT — `#000` mask paint hardcoded instead of a token.
- C3-F13 NIT — unused exports.
- C3-F14 NIT — `tbl--empty` branch unreachable.
- C3-F15 NIT — async render behavior documented in a comment only.

W2 open items, verified this wave:

| W2 item | W3 verdict |
|---|---|
| 1. badge word leaks into accessible names | real (→ C2-A5 / C3-F2) — fixed in W4 (D2 `row__label-text` span) |
| 2. btn--danger 4.17:1 on slate-noir | worse than measured: 11/20 themes (C1-F1) — fixed in W4 (D2+D3) |
| 3. store.onChange has no unsubscribe | latent — no page subscribes today; additive re-shape still open if ever needed |
| 4. c.select lacks setValue | verified real — the API exists and works; the cloud-page rebuild is a simplification, not a defect |
| 5. controls do not self-roll-back visuals | verified real (the rollback path works); C3-F3 found an identity race inside it — fixed in W4 (D4) |
| 6. remove the stand-down shims | verified deletable, zero reliance — done in W4 (D5, −162 lines) |
| 7. playground dialog host lingers in the DOM | by-design (in-page host per the stage-focus contract) — closed |

### W3-C4 — interactions

- C4-1 MAJOR — tab-pill vertical clip: another module's translateY
  clobbers the pill's transform (its Y position is not preserved).
- C4-2 MAJOR — switcher double-drive: the theme menu is driven by two
  owners (switcher logic + origin-menu).
- C4-3 MAJOR — expand focus race: inert removal is asynchronous
  (MutationObserver), so first focus lands on an inert page.
- C4-4 NIT — reveal instant-scroll skip: mask sweep never plays for
  sections reached by instant scroll.
- C4-5 NIT — skeleton retry button's magnet never wires.
- C4-6 NIT — stage-focus Escape listener sits on the document body.
- C4-7 NIT — tall-section threshold: reveal assumes viewport-height
  sections; taller ones reveal too late.
- C4-8 NIT — stale shim-era comment in expand.ts.

Per-module verdict:

| Module | Verdict |
|---|---|
| magnetic | solid |
| tab-pill | needs fix — C4-1 (integration collision, not a module defect) |
| skeleton | solid (retry magnet unwired — C4-5) |
| origin-menu | needs fix — C4-2 (double-drive with the switcher) |
| expand | needs fix — C4-3 (focus race) + the carrier contract (A2) |
| crossfade-icon | solid |
| rubber-band | solid |
| reveal-mask | minor — C4-4, C4-7 |
| stage-focus | minor — C4-6 |

All reduced-motion guards present; `initAll` is double-run safe.

### W3-C5 — edge cases

- C5-1 MAJOR — dictionary long text: a single 2380px-wide cell (no wrap
  boundary) blows the table layout.
- C5-2 MAJOR — 360px viewport: topbar overflows and the tabnav collapses
  to 0px height.
- C5-3 MINOR — a 500-char hotkey string renders a chip wider than its
  row.
- C5-4 MINOR — the "no match" line does not wrap.
- C5-5 MINOR — no numeric range validation (absurd persisted values
  render absurd sliders).
- C5-6 NIT — gallery has an 8px horizontal overflow at 360px.

Could NOT break (attempted, survived): XSS (the one innerHTML sink is a
static whitelist; all user data goes through textContent) · unknown
theme id (falls back to the default) · localStorage quota exhaustion
(the fallback engages) · hostile persisted settings (coerced to the
schema) · rapid navigation 20× (zero doc-level listener growth) ·
consent gate under abuse · rapid toggles converge · host-webview guards
hold.

### W3-C6 — performance

Measurements: listener delta +201 per lap = attaches on discarded
per-route DOM (0 same-element duplicates, live nodes constant at 389,
heap 2.4–2.8MB with GC) · route switches ≤2 vsync (33.3ms = the
double-rAF floor) · cold boot DCL 47ms, 42 modules, 298KB · initAll
0.014–0.085ms · applyTheme 0.010ms (cached string).

- PERF-1 MINOR — eager page modules: all pages load at boot.
- PERF-2 NIT — wave-bar height transition animates layout.
- PERF-3 NIT — micro-cost tail (no user-visible effect).
- PERF-4 NIT — micro-cost tail (no user-visible effect).

### W3-C7 — consistency

- C7-1 MINOR — `sound_enabled` + `sound_volume` never exposed (feedback
  settings unreachable from the GUI).
- C7-2 MINOR — `inject_delay_ms` never exposed.
- C7-3 MINOR — `use_remote` + `remote_endpoint` never exposed (the
  remote engine is unusable from the GUI).
- C7-4 — `hotkey_code` unexposed: intentional? — resolved intentional
  (Windows vkey fallback, engine-side; the web GUI captures hotkey
  strings).
- C7-5 MINOR — `gui_theme` has two sources (the switcher's localStorage
  write beside the store key).
- C7-6 MINOR — playground unreachable from the app nav.
- C7-7 NIT — `Page.nav` dead export in the router.
- C7-8 MINOR — docs drift: the CONVENTIONS file map is stale (menu.ts
  gone, components/index.ts + settings defaults/events missing, styles/
  subdirectories undocumented).
- C7-9 MINOR — docs drift: the CONVENTIONS Git section falsely claims CI
  would catch dist drift via `npm run check`.
- C7-10 MINOR — jargon in speech-page copy.
- C7-11 MINOR — jargon in cloud-page copy.
- C7-12 MINOR — label inconsistency across list pages (same action,
  different wording).
- C7-13 NIT — glyph inconsistency (icon+word pairs not uniform).
- C7-14 NIT — one glyph reused for two different actions.
- C7-15 NIT — unused design token.
- C7-16 NIT — token value duplicated where a reference would do.
- C7-17 NIT — token naming drift.
- C7-18 NIT — the table-expand markup contract is not documented in the
  CONVENTIONS DOM conventions.

Coverage table (37 schema keys, verified 3 ways: defaults ↔ README
settings reference ↔ per-page wiring — zero helper-number mismatches):

| Page | Keys exposed at W3 | Gap |
|---|---|---|
| Speech | 16 | inject_delay_ms, sound_enabled, sound_volume |
| Cloud | 5 | use_remote, remote_endpoint |
| All other pages | complete | — |
| By design | hotkey_code unexposed (Windows vkey, engine-side) | intentional |

Theme completeness + nav structure: PASS.

## Disposition into W4 (Wave D)

Every BLOCKER/MAJOR and the actionable MINORs were dispatched to the W4
fix agents with disjoint file ownership (see W4-FIXES.md). Headline
mapping: A1 → D5 (shim deletion) · A2 → D2 (disclosure button, role=row
restored) · A3/C4-2 → D3 (switcher rewrite, single-owner) · A4 → D3
(accent 3.96→5.14:1) · C1-F1/C3-F1 → D2+D3 (onErr token + library
pairing; validator now checks the pair — the CI gap closes) · C1-F2 →
D3+D2 (border tokens + `--c-border` consumption) · C4-1 → D1 (Y
preservation) · C4-3 → D1 (synchronous inert removal) · C5-1 → D5
(ellipsis) · C5-2 → D6 (responsive topbar) + D3 (gallery 360px fit) ·
C7-1..3 → D4 (speech 16→19, cloud 5→7) · C7-8/9/18 → D7 (this record
set). Residuals deliberately carried (none blocking): PERF-1 eager
modules (accepted with measurements), C1-F6 chart label size, C1-F8/F9
POLISH affordances, C3-F9 toolbar dedup, assorted NIT tails.
