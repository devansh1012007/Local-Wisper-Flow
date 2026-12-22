/** Cleanup — the local LLM that polishes dictated text. Owner: W2-B4.
 *
 *  One ledger page in three groups (Model / Rules / Snippets and commands)
 *  whose helpers mirror the README "Settings reference" wording. The empty
 *  llm_model_path gates the page: the Model row's badge says "Cleanup off",
 *  the Rules controls render disabled and a one-line muted note explains
 *  why. The gate re-syncs LIVE (no page re-render) when the model path or
 *  the enable toggle commits: badges swap in place via replaceWith and the
 *  controls flip their disabled state through the same ARIA the component
 *  factories use for options.disabled. */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';
import type { SettingsState } from '../settings/types.js';

const SNIPPET_MODES: Array<{ value: SettingsState['snippet_mode']; label: string }> = [
  { value: 'whole', label: 'Whole' },
  { value: 'prefix', label: 'Prefix' },
];

/** A quiet group label between ledger rows (styled in pages/cleanup.css). */
function group(title: string): HTMLElement {
  const h = document.createElement('h3');
  h.className = 'cleanup-group';
  h.textContent = title;
  return h;
}

/** Put a status badge inline after the row label (the marked row's label
 *  becomes a flex line in cleanup.css). */
function labelBadge(row: HTMLDivElement, badge: HTMLElement): void {
  const label = row.querySelector('.row__label');
  if (label instanceof HTMLElement) label.append(badge);
}

/** Flip a factory-built control's disabled state in place — the same states
 *  the factories apply for options.disabled (markup contracts documented in
 *  components/controls.ts): toggle = aria-disabled + tabIndex, slider =
 *  aria-disabled on the root plus a disabled native input. */
function setControlDisabled(control: HTMLElement, disabled: boolean): void {
  if (control.classList.contains('toggle')) {
    control.setAttribute('aria-disabled', disabled ? 'true' : 'false');
    control.tabIndex = disabled ? -1 : 0;
    return;
  }
  if (control.classList.contains('slider')) {
    control.setAttribute('aria-disabled', disabled ? 'true' : 'false');
    const input = control.querySelector('.slider__input');
    if (input instanceof HTMLInputElement) input.disabled = disabled;
  }
}

function render(root: HTMLElement): void {
  const s = store.get();
  const hasModel = s.llm_model_path.trim() !== '';

  const sec = c.section(
    'Cleanup',
    'An optional local LLM polishes dictated text before it is pasted. Everything runs on this machine.',
  );
  sec.classList.add('cleanup-page');
  sec.setAttribute('data-reveal', '');

  // ---- Model: the path IS the switch — empty disables cleanup ----------
  let modelBadge = c.statusBadge(
    hasModel ? 'ok' : 'idle',
    hasModel ? 'Model set' : 'Cleanup off',
  );
  const modelRow = c.row(
    'Model',
    c.input(s.llm_model_path, (v) => {
      void store.save({ llm_model_path: v })
        .then((merged) => {
          syncGate(merged);
        })
        .catch(() => {
          syncGate(store.get()); // rolled back — mirror the store, not the input
        });
    }, { mono: true, width: '320px' }),
    'Qwen2.5 1.5B Instruct GGUF — empty disables cleanup',
  );
  modelRow.classList.add('cleanup-model-row');
  labelBadge(modelRow, modelBadge);
  sec.append(modelRow);

  // ---- Rules: LLM cleanup behaviour ------------------------------------
  sec.append(group('Rules'));

  const note = document.createElement('p');
  note.className = 'cleanup-note';
  note.textContent = 'Set a model path to enable cleanup rules';
  note.hidden = hasModel;
  sec.append(note);

  const enableToggle = c.toggle(s.cleanup_enabled, (v) => {
    void store.save({ cleanup_enabled: v })
      .then((merged) => {
        syncGate(merged);
      })
      .catch(() => {
        syncGate(store.get());
      });
  }, { disabled: !hasModel });

  const minWords = c.slider(s.cleanup_min_words, 1, 20, 1, (v) => {
    void store.save({ cleanup_min_words: v });
  }, { disabled: !hasModel || !s.cleanup_enabled });

  const timeout = c.slider(s.cleanup_timeout_ms, 500, 10000, 250, (v) => {
    void store.save({ cleanup_timeout_ms: v });
  }, { unit: 'ms', disabled: !hasModel || !s.cleanup_enabled });

  sec.append(
    c.row('Enable cleanup', enableToggle, 'LLM cleanup of dictated text'),
    c.row('Minimum words', minWords, 'Skip cleanup below this word count'),
    c.row('Timeout', timeout, 'Give up on cleanup after this long'),
    // a pipeline rule, not an LLM one — it stays enabled without a model
    c.row(
      'Aggressive commands',
      c.toggle(s.spoken_commands_aggressive, (v) => {
        void store.save({ spoken_commands_aggressive: v });
      }),
      'Rewrite commands inside sentences',
    ),
  );

  // ---- Snippets and commands -------------------------------------------
  sec.append(group('Snippets and commands'));
  sec.append(
    c.row(
      'Snippet mode',
      c.select(s.snippet_mode, SNIPPET_MODES, (v) => {
        const match = SNIPPET_MODES.find((m) => m.value === v);
        if (match) void store.save({ snippet_mode: match.value });
      }),
      'whole replaces the full spoken phrase; prefix expands after the first word',
    ),
    c.row(
      'Command timeout',
      c.slider(s.command_timeout_ms, 1000, 20000, 500, (v) => {
        void store.save({ command_timeout_ms: v });
      }, { unit: 'ms' }),
      'Budget for command-mode LLM edits',
    ),
  );

  root.append(sec);

  /** Re-sync the model gate from a settled state — badge swap in place,
   *  note visibility and the ARIA-disabled flips, no page re-render. Called
   *  from the save continuations of llm_model_path / cleanup_enabled (merged
   *  state on success, rolled-back store on rejection) so the controls
   *  always mirror the store. */
  function syncGate(state: SettingsState): void {
    const model = state.llm_model_path.trim() !== '';
    const next = c.statusBadge(model ? 'ok' : 'idle', model ? 'Model set' : 'Cleanup off');
    modelBadge.replaceWith(next);
    modelBadge = next;
    note.hidden = model;
    // keep the toggle honest too (the factory does not roll itself back)
    enableToggle.setAttribute('aria-checked', state.cleanup_enabled ? 'true' : 'false');
    setControlDisabled(enableToggle, !model);
    const locked = !model || !state.cleanup_enabled;
    setControlDisabled(minWords, locked);
    setControlDisabled(timeout, locked);
  }
}

export function register(): void {
  registerPage({ id: 'cleanup', title: 'Cleanup', nav: true, render });
}
