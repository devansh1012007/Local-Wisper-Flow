/** Shared page helpers — code used by more than one page under src/pages/.
 *  Pages never import each other; anything two pages both need lands here
 *  instead, so there is exactly ONE implementation to keep honest.
 *  Owner: list-pages fixer (W4-D5); engine-key helpers added by W6-D3
 *  (used only by D3's pages: speech + home). */

import { store } from '../settings/store.js';
import type { SettingsState } from '../settings/types.js';

/** ISO timestamp → local HH:MM (24h, zero-padded); bad input passes through.
 *
 *  THE one time formatter for the list pages (History rows, Home recent
 *  list). The zero-padded 24h form is chosen over toLocaleTimeString
 *  deliberately: it is deterministic and locale-independent — identical in
 *  every locale the host machine may carry (a locale-formatted list would
 *  render differently per user and re-introduce the divergence this
 *  helper exists to remove) — and it is fixed-width, so the tabular-nums
 *  ledger columns never reflow. */
export function fmtTime(iso: string): string {
  const d = new Date(iso);
  if (Number.isNaN(d.getTime())) return iso;
  const hh = String(d.getHours()).padStart(2, '0');
  const mm = String(d.getMinutes()).padStart(2, '0');
  return `${hh}:${mm}`;
}

/* ---- engine-key boundary (W6-D3; keys landed in the schema at W6
 * integration) ----------------------------------------------------------
 *
 * Engine-schema settings keys the D3 pages wire: mic_device,
 * dictation_enabled, quiet_speech_boost (all real engine keys,
 * SettingsStore::BuildSchema() src/core/SettingsStore.cpp:74,85,105 —
 * now also typed in settings/types.ts + defaults.ts, landed by the lead
 * at integration). Kept as a widened intersection so the page reads
 * stay uniform and future engine-only additions have a documented seam. */

/** Engine-schema settings keys wired by the speech/home pages. */
export type EngineKeys = {
  /** Engine String, default "" — "" = the system default capture device
   *  (src/main.cpp W08-1; read once at engine startup). */
  mic_device?: string;
  /** Engine Bool, default true — the master dictation gate (hotkey and
   *  trigger events are ignored engine-side while it is off). */
  dictation_enabled?: boolean;
  /** Engine Bool, default false — lifts quiet speech segments before STT. */
  quiet_speech_boost?: boolean;
};

/** Settings snapshot widened with the engine keys above. */
export type EngineSettings = SettingsState & EngineKeys;

/** store.get() through the EngineSettings lens: ONE documented widening
 *  cast (SettingsState is assignable to EngineSettings — the extras are
 *  optional) shared by every page that reads engine keys the schema does
 *  not type yet. */
export function engineSettings(): EngineSettings {
  return store.get() as EngineSettings;
}

/** Save a patch of engine keys the SettingsState type does not carry yet.
 *  The patch is built against the intersection so the literal at the call
 *  site is fully checked, then handed to store.save() as a plain
 *  structural assignment (a non-fresh object may carry the extra optional
 *  keys; the store's validEntries() is the acceptance boundary). */
export function saveEngineKeys(patch: Partial<EngineKeys>): Promise<SettingsState> {
  const p: Partial<EngineSettings> = patch;
  return store.save(p);
}

/** Wrap a Text cell's raw text node in an ellipsis clip (`.cell-clip`).
 *  The row chevron lives in the SAME last cell (c.table contract), so the
 *  clip must reserve its width — a td-level overflow would swallow it. */
export function clipTextCell(td: HTMLTableCellElement): void {
  const first = td.firstChild;
  if (first === null || first.nodeType !== Node.TEXT_NODE) return;
  const clip = document.createElement('span');
  clip.className = 'cell-clip';
  td.insertBefore(clip, first);
  clip.appendChild(first);
}
