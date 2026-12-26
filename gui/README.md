# Local WisperFlow — Windows GUI (web front-end)

The redesigned Windows GUI: HTML + CSS + TypeScript, zero runtime
dependencies, themed (20 color themes), built for WebView2 hosting in the
Windows app and fully usable in any browser for development. The frozen
Dear ImGui tree (`src/ui/`, QUESTIONS #12) is untouched.

## Quick start

```sh
cd gui
npm install          # typescript only (devDependency)
npm run verify       # typecheck + build + the theme contrast gate
                     # (fails the build on a WCAG violation)
npm run serve        # http://localhost:8080
```

Then open <http://localhost:8080/> (app) and <http://localhost:8080/themes.html>
(the 20-theme gallery draft). ES modules require http(s) — opening
`index.html` via `file://` will not execute the app.

## Docs

- `CONVENTIONS.md` — the law: file ownership, data-attribute hooks, BEM,
  contrast + reduced-motion policy, the nine micro-interactions brief.
- `docs/design/WEB_GUI.md` — architecture: host bridge, theme engine,
  WebView2 protocol, migration path.

## Layout

```
index.html      app shell (top strip + page root)
themes.html     theme gallery — all 20 theme drafts
styles/         tokens.css (design tokens) · base.css · components.css ·
                interactions.css (aggregator) → interactions/ (the 9
                micro-interaction module files) · pages.css (aggregator)
                → pages/ (the 13 per-page module files)
src/            TypeScript modules (see CONVENTIONS.md file map);
                src/pages/shared.ts is the cross-page helper module
                (fmtTime, cell clipping) — pages never import each other
dist/           committed tsc output — the app runs without a build
```

## Settings coverage

The settings pages mirror the engine schema (`SettingsStore::BuildSchema()`,
mirrored by `src/settings/defaults.ts`); every control commits through the
store. Engine-key coverage per page:

| Page | Keys | Coverage |
|---|---|---|
| Home | 1 | `dictation_enabled` (master dictation toggle); the hero shows the configured hotkey |
| Speech | 21 | hotkey strings (the input helpers teach the engine's grammar: `RightAlt`, no spaces), capture timing, Whisper model + language, VAD, streaming, `mic_device` (text — empty = system default), `quiet_speech_boost`, tones |
| Cloud | 6 | provider + consent gate, `stt_cloud_dictionary_off` (issue #40: keep dictionary terms off cloud requests — the consent copy names them), language hint, request timeout, clip budget |
| Cleanup | 7 | model gate, rules, `snippet_mode` (the engine's two real modes: Whole — full spoken phrase; Contains — inline whole words), command timeout |
| History | 3 | Retention: `keep_raw_in_history`, `history_max_entries`, `history_max_age_days` |
| Dictionary | 1 | `dictionary_fuzzy` |
| Privacy | 2 | `history_enabled`, `debug_log_transcripts` |

`gui_theme` (GUI-only) is owned by the topbar theme switcher and the gallery
— both persist through the settings store.

The remote-engine keys (`use_remote`/`remote_endpoint`) are reserved and not
editable here: the gRPC client was removed (issue #42) so the engine has no
remote provider to instantiate, and the TUI hides them with the same reserved
note. `hotkey_code` is also intentionally absent — it is the engine-side
legacy Windows vkey fallback; the GUI captures hotkey strings instead.

## CI

`.github/workflows/gui.yml` typechecks, builds and runs the theme
contrast gate on every change under `gui/` (pinned SHAs, 8-minute job
timeout); a theme that breaks the contrast policy fails the build.
