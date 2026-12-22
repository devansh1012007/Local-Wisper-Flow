/** Privacy — what stays on this machine, what never leaves it. Owner: W2-B4.
 *
 *  Two live rows (local history / transcript logging) plus two informational
 *  groups whose copy mirrors the README "Privacy" section and PRIVACY.md in
 *  meaning. The transcript-logging badges swap IN PLACE on every settled
 *  save — no page re-render, no MutationObserver: refs are replaced via
 *  replaceWith from the save continuation. */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';

/** A quiet group label between ledger rows (styled in pages/privacy.css). */
function group(title: string): HTMLElement {
  const h = document.createElement('h3');
  h.className = 'privacy-group';
  h.textContent = title;
  return h;
}

/** Placeholder control for an informational row that carries only a helper
 *  (keeps the ledger grid's label | control shape). */
function emptyControl(): HTMLSpanElement {
  return document.createElement('span');
}

function render(root: HTMLElement): void {
  const s = store.get();

  const sec = c.section(
    'Privacy',
    'Local-first by design. No telemetry, no accounts, no network except what you explicitly turn on.',
  );
  sec.classList.add('privacy-page');
  sec.setAttribute('data-reveal', '');

  // ---- Data on this machine ---------------------------------------------
  sec.append(group('Data on this machine'));

  let logBadge = c.statusBadge(
    s.debug_log_transcripts ? 'err' : 'ok',
    s.debug_log_transcripts ? 'Transcripts logged' : 'Not logged',
  );
  const debugToggle = c.toggle(s.debug_log_transcripts, (v) => {
    void store.save({ debug_log_transcripts: v })
      .then((merged) => {
        syncLogging(merged.debug_log_transcripts);
      })
      .catch(() => {
        syncLogging(store.get().debug_log_transcripts); // rolled back
      });
  });
  const debugRow = c.row(
    'Log transcripts',
    debugToggle,
    'WARNING: dictated text is written to the local log',
  );
  debugRow.classList.add('privacy-log-row');
  const debugLabel = debugRow.querySelector('.row__label');
  if (debugLabel instanceof HTMLElement) debugLabel.append(logBadge);

  sec.append(
    c.row(
      'Local history',
      c.toggle(s.history_enabled, (v) => {
        return store.save({ history_enabled: v });
      }),
      'Keep a local history of transcripts',
    ),
    debugRow,
  );

  // ---- What the app never does ------------------------------------------
  sec.append(group('What the app never does'));
  sec.append(
    c.row('Telemetry', c.statusBadge('ok', 'None')),
    c.row('Accounts', c.statusBadge('ok', 'None')),
    c.row(
      'Network',
      c.statusBadge('idle', 'Local only'),
      'Cloud STT stays off until you opt in (Settings > Cloud) and supply an environment key',
    ),
    c.row(
      'Model downloads',
      emptyControl(),
      'Only from the pinned host, SHA-256 verified (setup and model install)',
    ),
  );

  // ---- Logs --------------------------------------------------------------
  sec.append(group('Logs'));
  let logsWord = c.statusBadge(
    s.debug_log_transcripts ? 'err' : 'ok',
    s.debug_log_transcripts ? 'Yes — until disabled' : 'Never',
  );
  sec.append(
    c.row('Transcript text in logs', logsWord),
    c.row(
      'Crash reports',
      c.statusBadge('idle', 'Local file'),
      'Redacted by local-wisper-flow report before sharing',
    ),
  );

  root.append(sec);

  /** Swap both logging badges in place (the label badge and the Logs row)
   *  and keep the toggle honest on rollback. Runs from the save
   *  continuations only — no observer, no re-render. */
  function syncLogging(on: boolean): void {
    debugToggle.setAttribute('aria-checked', on ? 'true' : 'false');
    const nextLog = c.statusBadge(
      on ? 'err' : 'ok',
      on ? 'Transcripts logged' : 'Not logged',
    );
    logBadge.replaceWith(nextLog);
    logBadge = nextLog;
    const nextWord = c.statusBadge(
      on ? 'err' : 'ok',
      on ? 'Yes — until disabled' : 'Never',
    );
    logsWord.replaceWith(nextWord);
    logsWord = nextWord;
  }
}

export function register(): void {
  registerPage({ id: 'privacy', title: 'Privacy', nav: true, render });
}
