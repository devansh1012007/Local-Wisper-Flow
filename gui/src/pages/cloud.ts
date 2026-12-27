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
 *  Issue #40: a cloud request carries more than audio — the personal
 *  dictionary's terms ride along as provider hints (keyterms/keywords),
 *  so the consent copy names them and the dictionary row below is the
 *  stt_cloud_dictionary_off opt-out (audio-only requests).
 *
 *  W5-R4-F2: there is no Remote engine section. use_remote/remote_endpoint
 *  are schema keys the engine never consumes (the gRPC client was removed,
 *  issue #42; ConfigManager::UseRemote() is unused), so editable controls here
 *  would promise routing that cannot happen — one static reserved note
 *  replaces them, mirroring the TUI's R17-3 "reserved, not wired" stance.
 *
 *  Issue #54: a Connection section — the "last engine" honest static view
 *  (today's bridge carries settings only, so this page never pretends to
 *  know the live routing) plus the provider test button, wired to the
 *  optional sttTest host command. Standalone (mock host) answers with the
 *  honest refusal, mirroring #48's level-events honesty; a webview host
 *  without the C++ command rejects and the failure is surfaced, never
 *  faked.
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
    'Dictation stays on-device by default. Cloud providers are opt-in, gated by explicit consent; an active provider receives your audio and the terms of your personal dictionary (the row below excludes them). API keys come from the environment — never from config.json, never logged.'));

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

  const consentRow = c.row('I understand audio will be sent to the provider, and personal dictionary terms unless excluded below',
    c.toggle(s.stt_consent_accepted, (v) => {
      void store.save({ stt_consent_accepted: v })
        .then((merged) => sync(merged))
        .catch(() => sync(store.get()));
    }),
    'Audio is encoded in memory and never touches disk; dictionary terms (up to 200) ride along as recognition hints when included; logs carry metadata only');

  /* Issue #40 opt-out: stt_cloud_dictionary_off (schema default false =
   * terms ride along, the pre-#40 behavior). The toggle shows the SEND
   * sense (on = terms included) and saves the inverted opt-out key. The
   * engine pins the term list when it builds the provider at startup, so
   * a change applies after restart — same restart semantics as the
   * provider pick. */
  const dictionaryRow = c.row('Send personal dictionary terms',
    c.toggle(!s.stt_cloud_dictionary_off, (v) => {
      void store.save({ stt_cloud_dictionary_off: !v })
        .then((merged) => sync(merged))
        .catch(() => sync(store.get()));
    }),
    'Cloud requests carry the terms as recognition hints (up to 200, provider-filtered); off sends audio only — applies after restart. Local Whisper never uploads anything; the local dictionary keeps working either way.');

  /* ================== Request shape (cloud providers only) ============ */
  const shape = reveal(c.section(
    'Request shape',
    'Per-request knobs for the hosted provider.'));
  shape.append(
    c.row('Language hint',
      c.input(s.stt_language, (v) => {
        return store.save({ stt_language: v });
      }, { mono: true, placeholder: 'en,hi' }),
      'ISO code or comma list — see the cloud STT guide in the repository docs for per-provider mapping'),
    c.row('Request timeout',
      c.slider(s.stt_timeout_ms, 2000, 30000, 500, (v) => {
        return store.save({ stt_timeout_ms: v });
      }, { unit: 'ms' }),
      'Per-request timeout; failures fall back to local Whisper'),
    c.row('Clip budget',
      c.slider(s.stt_max_clips, 10, 80, 5, (v) => {
        return store.save({ stt_max_clips: v });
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
      'Use the Test connection button above (or "local-wisper-flow stt test") on a machine with a real key before trusting a cloud path — see the cloud STT guide in the repository docs'),
  );

  sec.append(providerRow, muted, consentRow, dictionaryRow);

========== Remote engine (reserved) ======================== */
=======
  /* ================== Connection (issue #54) ============================ */
  /* The "last engine" row is the honest static view: the HostBridge carries
   * settings, not the daemon's routing state, so this page says exactly
   * where the live answer lives instead of guessing. The test button is
   * wired to the optional sttTest host command; every outcome (including
   * the standalone refusal) is rendered verbatim - never fabricated. */
  const connection = reveal(c.section(
    'Connection',
    'Which engine handled the last dictation, and a live check of the configured provider before trusting it.'));

  const engineRow = c.row('Last engine used',
    c.statusBadge('idle', 'Not visible here'),
    'The settings bridge carries no runtime routing status yet — run "local-wisper-flow status" (the "last stt" row) or open the daemon TUI status overlay (i) to see cloud vs local and the fallback reason.');

  /* The test row: a ghost button + a result badge whose helper carries the
   * outcome. The badge element is rebuilt on every state change (the
   * statusBadge kind is fixed at build time); the helper text is swapped
   * through the row's .row__helper, the providerRow precedent. */
  const testBadgeHost = document.createElement('span');
  const initialBadge = c.statusBadge('idle', 'Not tested');
  testBadgeHost.appendChild(initialBadge);

  function setTestBadge(badge: HTMLElement): void {
    testBadgeHost.replaceChildren(badge);
  }

  const TEST_HELPER_REST =
    'Sends 0.1 s of silence through the configured provider — the redacted category and latency come back; nothing real is recorded or sent.';
  const testRow = c.row('Test connection',
    cluster(
      c.button('Test provider', () => { void runTest(); }, { variant: 'ghost' }),
      testBadgeHost,
    ),
    TEST_HELPER_REST);
  const testHelper = testRow.querySelector<HTMLElement>('.row__helper');
  testHelper?.setAttribute('aria-live', 'polite');

  function setTestResult(badge: HTMLElement, helper: string): void {
    setTestBadge(badge);
    if (testHelper !== null) testHelper.textContent = helper;
  }

  async function runTest(): Promise<void> {
    const host = store.host;
    if (host.sttTest === undefined) {
      // Older host build: the command is not part of its bridge. Honest
      // refusal, same shape as the mock's - never a silent no-op.
      setTestResult(
        c.statusBadge('warn', 'Unsupported'),
        'This host does not expose the provider test (issue #54) — run "local-wisper-flow stt test" on the machine with your key.',
      );
      return;
    }
    setTestResult(
      c.statusBadge('accent', 'Testing'),
      'Sending 0.1 s of silence to the configured provider…',
    );
    try {
      const outcome = await host.sttTest();
      if (!outcome.attempted) {
        setTestResult(
          c.statusBadge('warn', 'Not tested'),
          outcome.detail || 'The provider test was refused by the host.',
        );
        return;
      }
      if (outcome.ok) {
        setTestResult(
          c.statusBadge('ok', 'Reachable'),
          `${outcome.provider} answered in ${outcome.latencyMs} ms (0.1 s of silence, nothing real sent).`,
        );
        return;
      }
      setTestResult(
        c.statusBadge('err', 'Failed'),
        `${outcome.provider} failed with category "${outcome.category}" (${outcome.latencyMs} ms) — dictations fall back to local Whisper with the same category.`,
      );
    } catch (err) {
      // A webview host without the C++ command: the request rejects (10 s
      // host timeout) - surface the failure honestly.
      const message = err instanceof Error ? err.message : String(err);
      setTestResult(
        c.statusBadge('err', 'No answer'),
        `The host did not answer the provider test: ${message}`,
      );
    }
  }

  connection.append(engineRow, testRow);

    /* ================== Remote engine (reserved) ======================== */

  /* W5-R4-F2: use_remote/remote_endpoint keep their schema entries
   * (settings defaults/types carry them for the future wiring) but get NO
   * controls — the gRPC client was removed (issue #42), so
   * the honest page says so in one muted line (TUI precedent: R17-3,
   * src/ui/tui/SettingsMenuModel.cpp hides both keys as reserved). */
  const reserved = document.createElement('p');
  reserved.className = 'cloud-muted';
  reserved.textContent =
    'Remote inference engine is reserved for a future build \u2014 not configurable yet.';

  page.append(sec, connection, shape, failure, reserved);

  sync(s); // initial visibility pass
  root.append(page);
}

export function register(): void {
  registerPage({ id: 'cloud', title: 'Cloud', nav: true, render });
}
