# WEB GUI W5 — consolidated review record (post-PR-17 bug hunt)

Date: 2026-12-23 · Branch: `linux/ubuntu-24.04` · head a456a7e (PR #17 state).
Seven reviewers (W5-R1…W5-R7), one perspective each, all under tight
time-boxed dispatch (two runs: the first attempt timed out on three
browser-heavy scopes; R1/R2/R3/R6/R7 were re-dispatched leaner and all
completed). Reports: `W5-R{1..7}.md` in this directory.

Wave totals: **0 BLOCKER · 10 MAJOR/MEDIUM-class · 20 MINOR-class · 20 NIT/info**
(condensed below; severity labels differ slightly per report — mapped here
to a common scale).

## Reviewer summary

| Reviewer | Scope | Verdict |
|---|---|---|
| W5-R1 | Browser/WebView2 compatibility (CSS features, JS APIs, host bridge) | CLEAN — 3 info notes, all fallback-protected; host-webview contract exact |
| W5-R2 | Live behavioral walk (12 routes, themes, dialogs, quota, reload) | 7/7 checklist PASS; 1 low (h1), 3 info |
| W5-R3 | Theme system (tokens, validator, gallery, switcher) | 2 Medium (ungated onAccent/accentHover pair failing 5/20; gallery pick reverted at boot) + 5 Low |
| W5-R4 | Settings/host contract vs the C++ engine schema | 5 MAJOR (lying surfaces) + 5 MINOR + 5 NIT; defaults/types themselves verified clean |
| W5-R5 | CSS architecture (cascade, dead CSS, dedup, tokens) | 7 MINOR + 9 NIT; no !important abuse; breakpoints consistent |
| W5-R6 | Keyboard/AT stress (native key events) | 8/10 PASS — 2 FAIL: Escape does not collapse an expanded row; successful saves silent |
| W5-R7 | Data integrity (store, rollback, persistence, corrupt/quota) | 1 MEDIUM + 4 MINOR; persistence matrix 3/3 PASS |

## Findings → W6 disposition (fix wave, 7 agents, disjoint ownership)

| id | finding | W6 owner |
|---|---|---|
| R3-F1 | `onAccent/accentHover` ungated; `.btn--primary:hover` <4.5:1 on 5/20 (rose-quartz 3.51, botanical-garden 3.60, desert-rose 3.71, arctic-frost 4.08, sunset-boulevard 4.19) | D2 |
| R3-F2 | Gallery "Use this theme" writes only `lwf-gui-theme`; app boot restores `gui_theme` from the settings store and silently reverts the gallery pick | D2 |
| R3-F3 | Ghost-hover (accent on accent-soft) ungated; 3 themes 2.92–2.96 vs 3:1 | D2 |
| R3-F4/F5 | `::selection` + `surfaceAlt` ungated/undocumented exemptions | D2 (docs) |
| R3-F7 | Gallery copy "hexes verbatim" oversells (sunset-boulevard 1/4, modern-minimalist 3/4 verbatim; ocean-depths + midnight-galaxy exact) | D2 |
| R6-F1 | Escape does NOT collapse an expanded row (no Escape handler in expand.ts; the documented stage-focus/table-expand contract promises it) | D1 |
| R5-F2 | Tab-pill fade-in dead (home.css opacity transition clobbered by tab-pill.css transform-only transition) | D1 |
| R5-F3 | Chevron rotate conflict: components.css 90° always beats expand.css 180° (dead rules) + expand.css clobbers the chevron color transition | D1 |
| R5-F7 | Persistent `will-change: transform` on every `[data-magnetic]` (10–20 permanent compositor layers/view) | D1 |
| R5-F15 | Skeleton retry focus-ring radius mismatch | D1 |
| R5-F8 | `.menu` transform-origin duplicated with disagreeing fallbacks (50% vs 0%) | D1 |
| R4-F1 | `snippet_mode` enum lies both ways: GUI offers `whole|prefix`, engine knows `whole|contains` (SnippetStore.cpp:211) — `prefix` silently behaves as `whole` | D3 |
| R4-F4 | `mic_device` missing: README promises "Settings > Speech" mic pick; no control exists | D3 |
| R4-F5 | Hotkey copy teaches "Right Alt" (with space) — engine grammar needs `RightAlt`; typed value dropped with a log-only warning | D3 |
| R4-F9 | Home hero hardcodes 'Right Alt', ignores in-state hotkey + engine fallback chain | D3 |
| R4-F6 | `dictation_enabled` (engine master toggle) unexposed | D3 |
| R4-F8 | `quiet_speech_boost` unexposed (speech); `dictionary_fuzzy` unexposed (dictionary) | D3 / D4 |
| R4-F10 | Onboarding dismissal reads localStorage directly (bridge bypass); document as GUI-local | D3 |
| R4-F2 | Cloud "Remote engine" edits dead keys (`use_remote`/`remote_endpoint` never instantiated; TUI precedent hides them as reserved) | D4 |
| R4-F7 | History retention keys (`keep_raw_in_history`/`history_max_entries`/`history_max_age_days`) unexposed | D4 |
| R4-F12/F11/F13 | README rail overclaims; VK_RMENU comment error; stale switcher comment | D7 / D2 |
| R2-F1 | All 12 app routes lack `<h1>` (titles are h2; only themes.html has h1) — app.ts:76 | D6 |
| R6-F2 | Successful saves silent (status region never changes; only failures toast) | D5 |
| R6-F3 | Tab buttons/disclose/theme trigger/brand lack the focus-ring radius refinement | D6 |
| R6-F5 | Disclose buttons share the generic label "Toggle row details" | D5 (table.ts single site) |
| R7-F1 | On host save failure the control keeps the failed value while the store rolls back (UI/store divergence; latent — mock never fails) | D5 |
| R7-F3 | A failed save can be resurrected as a later save's rollback target | D5 |
| R7-F5 | No `storage` event listener — second tab never sees changes | D5 |
| R4-F3 | 12/15 GUI RANGES narrower than engine clamps (SettingsStore.cpp) — drop-and-default misrepresents persisted state | D5 |
| R5-F1 | Tab-pill geometry split across home.css/tab-pill.css at equal specificity — fragile cascade | D6 (owner comment) + D1 (dead rules) |
| R5-F4 | Dead CSS: `.textarea` family unused (snippets builds a bare `<textarea>`), `.menu__icon`, `.menu__item--danger`, 4 `is-open` paths; `.snippets-area` uses `--c-hairline` not `--c-border` | D3 (snippets wires c.textarea) + D6 (dead CSS) |
| R5-F5 | 4 toolbar-scaffold CSS copies (~1.5–2 KB dedupable) | D6 |
| R5-F6 | No `forced-colors` fallback (Windows High Contrast) | D6 |
| R5-F10 | history.css `.btn--danger:active` redundant | D6 |
| R5-F16 | Stale `.is-open` doc in controls.ts | D5 |
| C1-F6 | Insights chart axis labels 10px (under the 12px floor) | D4 |

Deliberate residuals (documented decisions, unchanged): R2-F3 (dialog focus
artifact), R2-F4/R7-F4 (mock never fails — failure paths exercised via
quota simulation instead), R6-F4 (automatic tablist activation —
consistent + documented), R6-F6 (dialog host lingers by design), R3-F6
(gallery no-JS fallback is a message, not static cards), R5-F14 (27 CSS
requests — zero-dep by design), R7-F2 (mock read-merge-write non-atomicity —
browser-demo only), R7-F6 (profiles has no search — data is app-profile
rules, not user lists), F2 latency — none.
