/** Cloud STT — provider, consent gate, request shape, failure behavior.
 *  Owner: W2-B3 (Wave B). Cloud is strictly opt-in:
 *  - picking a provider other than 'local' NEVER saves while consent is
 *    off: the select reverts (rebuilt from the store's unchanged state),
 *    the "Consent required" badge appears and the provider row's helper
 *    swaps to "Accept the consent first" for a few seconds;
 *  - while consent is on, provider switches save normally;
 *  - API keys are never part of this page — they come from the environment
 *    (README "Cloud speech-to-text", docs/STT_CLOUD.md).
 *
 *  The Remote engine section at the end mirrors the streaming gating on the
 *  Speech page: the endpoint row is rebuilt disabled whenever use_remote is
 *  off (input[disabled] + aria-disabled + .is-disabled dim).
 */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import type { SelectOption } from '../components/index.js';
import { store } from '../settings/store.js';
import type { SettingsState } from '../settings/types.js';
import { initAll } from '../interactions/index.js';

type Provider = SettingsState['stt_provider'];

const PROVIDER_OPTIONS: SelectOption[] = [
  { value: 'local', label: 'Local — on-device Whisper' },
  { value: 'gnani', label: 'Gnani Prisma' },
  { value: 'elevenlabs', label: 'ElevenLabs Scribe' },
  { value: 'muse', label: 'Meta Muse Voice' },
];

const PROVIDER_VALUES: readonly string[] = PROVIDER_OPTIONS.map((o) => o.value);

/** Narrow a raw select value (string) to the schema union. */
function isProvider(v: string): v is Provider {
  return PROVIDER_VALUES.includes(v);
}

/** Resting helper under the provider row. */
const PROVIDER_HELPER = 'Cloud picks save only after the consent below is accepted.';
/** Helper swap shown while a pick was blocked by the consent gate. */
const BLOCKED_HELPER = 'Accept the consent first';

/** Pending helper-swap timer from a previous render, if any. */
let helperTimer = 0;

/** Flex cluster: a control + its status badge in one row's control column. */
function cluster(...els: HTMLElement[]): HTMLElement {
  const d = document.createElement('div');
  d.className = 'cloud-cluster';
  d.append(...els);
  return d;
}

/** data-reveal carrier — mask sweep on entry (reveal-mask.ts contract). */
function reveal(el: HTMLElement): HTMLElement {
  el.setAttribute('data-reveal', '');
  return el;
}

function render(root: HTMLElement): void {
  if (helperTimer !== 0) {
    window.clearTimeout(helperTimer);
    helperTimer = 0;
  }

  const s = store.get();
  const page = document.createElement('div');
  page.className = 'cloud-page';

  /* ============ Cloud speech-to-text (provider + consent) ============= */
  const sec = reveal(c.section(
    'Cloud speech-to-text',
    'Dictation stays on-device by default. Cloud providers are opt-in, gated by explicit consent. API keys come from the environment — never from config.json, never logged.'));

  /* The consent row is ALWAYS rendered so the recorded consent state stays
   * visible in every provider state; this badge marks "a cloud pick is
   * pending consent". */
  const consentBadge = c.statusBadge('warn', 'Consent required');

  /* Local-active line — visible only while the provider is local. */
  const muted = document.createElement('p');
  muted.className = 'cloud-muted';
  muted.textContent = 'Local Whisper is active — cloud options appear when you pick a provider';

  /* The four functions below (sync/commit/buildSelect/onPick) are function
   * declarations on purpose: buildSelect() runs at line "let providerSelect"
   * before onPick's textual position, and hoisting keeps that reference
   * sound. They only ever run at click/commit time, after every const and
   * let in this render scope has been initialized. */
  function sync(st: SettingsState): void {
    const local = st.stt_provider === 'local';
    muted.hidden = !local;
    shape.hidden = local;
    consentBadge.classList.toggle('visually-hidden', local || st.stt_consent_accepted);
    if (st.stt_consent_accepted) resetHelper();
  }

  function commit(patch: Partial<SettingsState>): void {
    void store.save(patch)
      .then((merged) => sync(merged))
      .catch(() => sync(store.get())); // store rolled back — mirror it
  }

  function buildSelect(): HTMLElement {
    return c.select(store.get().stt_provider, PROVIDER_OPTIONS, onPick);
  }

  function onPick(v: string): void {
    if (!isProvider(v)) return;
    if (v === 'local') {
      commit({ stt_provider: 'local' });
      return;
    }
    if (!store.get().stt_consent_accepted) {
      /* Consent gate: never save away from 'local'. c.select has no external
       * value setter, so the honest revert is a fresh select built from the
       * (unchanged) store; the fresh trigger needs its data-menu
       * interactions re-attached — initAll(sec) — because the router only
       * runs initAll once per route render. origin-menu returns focus to
       * the OLD trigger during close, so hand it to the fresh one. */
      const fresh = buildSelect();
      providerSelect.replaceWith(fresh);
      providerSelect = fresh;
      initAll(sec);
      const trigger = fresh.querySelector<HTMLElement>('[data-menu]');
      trigger?.focus();
      consentBadge.classList.remove('visually-hidden');
      flashBlockedHelper();
      return;
    }
    commit({ stt_provider: v });
  }

  let providerSelect = buildSelect();
  const providerRow = c.row('Provider',
    cluster(providerSelect, consentBadge),
    PROVIDER_HELPER);
  const providerHelper = providerRow.querySelector<HTMLElement>('.row__helper');
  providerHelper?.setAttribute('aria-live', 'polite');

  /** Swap the provider helper to the one-line gate message, auto-restore. */
  function flashBlockedHelper(): void {
    if (providerHelper === null) return;
    providerHelper.textContent = BLOCKED_HELPER;
    if (helperTimer !== 0) window.clearTimeout(helperTimer);
    helperTimer = window.setTimeout(() => {
      providerHelper.textContent = PROVIDER_HELPER;
      helperTimer = 0;
    }, 4000);
  }

  function resetHelper(): void {
    if (providerHelper === null) return;
    if (helperTimer !== 0) {
      window.clearTimeout(helperTimer);
      helperTimer = 0;
    }
    providerHelper.textContent = PROVIDER_HELPER;
  }

  const consentRow = c.row('I understand audio will be sent to the provider',
    c.toggle(s.stt_consent_accepted, (v) => {
      void store.save({ stt_consent_accepted: v })
        .then((merged) => sync(merged))
        .catch(() => sync(store.get()));
    }),
    'Audio is encoded in memory and never touches disk; logs carry metadata only');

  /* ================== Request shape (cloud providers only) ============ */
  const shape = reveal(c.section(
    'Request shape',
    'Per-request knobs for the hosted provider.'));
  shape.append(
    c.row('Language hint',
      c.input(s.stt_language, (v) => {
        void store.save({ stt_language: v });
      }, { mono: true, placeholder: 'en,hi' }),
      'ISO code or comma list — see the cloud STT guide in the repository docs for per-provider mapping'),
    c.row('Request timeout',
      c.slider(s.stt_timeout_ms, 2000, 30000, 500, (v) => {
        void store.save({ stt_timeout_ms: v });
      }, { unit: 'ms' }),
      'Per-request timeout; failures fall back to local Whisper'),
    c.row('Clip budget',
      c.slider(s.stt_max_clips, 10, 80, 5, (v) => {
        void store.save({ stt_max_clips: v });
      }),
      'Cloud request budget per dictation (30 s clips; Muse uses one request up to 10 min)'),
  );

  /* ================== Failure behavior (informational) ================ */
  const failure = reveal(c.section(
    'Failure behavior',
    'How cloud requests fail, and what to check before trusting one.'));
  failure.append(
    c.row('On failure', c.statusBadge('ok', 'Falls back'),
      'That utterance falls back to local Whisper'),
    c.row('Mid-utterance', c.statusBadge('idle', 'Never'),
      'Local is never upgraded to cloud mid-utterance'),
    c.row('First live check', c.statusBadge('warn', 'Manual'),
      'Do it on a machine with a real key before trusting a cloud path — see the cloud STT guide in the repository docs'),
  );

  sec.append(providerRow, muted, consentRow);

  /* ================== Remote engine (gRPC) ============================= */
  /* Same live gating as the streaming rows on the Speech page (speech.ts):
   * the endpoint row is a group REBUILT with options.disabled whenever
   * use_remote settles, so the input carries native disabled semantics
   * (input[disabled] + aria-disabled) and .is-disabled dims label + helper.
   * Values are re-read from the store so the row always mirrors the
   * persisted state. */
  const remote = reveal(c.section(
    'Remote engine',
    'Run the engine on another machine instead of this one.'));

  const buildEndpointRow = (disabled: boolean): HTMLElement => {
    const st = store.get();
    const group = document.createElement('div');
    group.className = 'cloud-remote';
    if (disabled) group.classList.add('is-disabled');
    group.append(
      c.row('Endpoint',
        c.input(st.remote_endpoint, (v) => {
          void store.save({ remote_endpoint: v });
        }, { mono: true, disabled, placeholder: 'localhost:50051' }),
        'gRPC target when remote is on'),
    );
    return group;
  };

  let endpointRow = buildEndpointRow(!s.use_remote);
  const syncEndpointRow = (remoteOn: boolean): void => {
    const next = buildEndpointRow(!remoteOn);
    endpointRow.replaceWith(next);
    endpointRow = next;
    // Re-attach the micro-interactions on the fresh row: the router runs
    // initAll once per route render, not after mid-page re-renders.
    initAll(remote);
  };

  remote.append(
    c.row('Use remote engine',
      c.toggle(s.use_remote, (v) => {
        void store.save({ use_remote: v })
          .then((merged) => syncEndpointRow(merged.use_remote))
          .catch(() => syncEndpointRow(store.get().use_remote));
      }),
      'Route STT and cleanup to the gRPC endpoint instead of local'),
    endpointRow,
  );

  page.append(sec, shape, failure, remote);

  sync(s); // initial visibility pass
  root.append(page);
}

export function register(): void {
  registerPage({ id: 'cloud', title: 'Cloud', nav: true, render });
}
