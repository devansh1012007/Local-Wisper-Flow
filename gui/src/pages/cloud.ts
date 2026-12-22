/** Cloud STT — provider, consent gate, language hint (working skeleton;
 *  Wave B deepens this file). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';
import type { SettingsState } from '../settings/types.js';

type Provider = SettingsState['stt_provider'];

const PROVIDERS = [
  { value: 'local', label: 'Local (on-device)' },
  { value: 'gnani', label: 'Gnani' },
  { value: 'elevenlabs', label: 'ElevenLabs' },
  { value: 'muse', label: 'Muse' },
] as const;

/** Flex cluster for a control + its status badge inside one row. */
function cluster(...els: HTMLElement[]): HTMLElement {
  const d = document.createElement('div');
  d.style.display = 'flex';
  d.style.alignItems = 'center';
  d.style.gap = 'var(--space-3)';
  d.append(...els);
  return d;
}

function render(root: HTMLElement): void {
  const s = store.get();
  const sec = c.section('Cloud speech', 'Optional hosted providers, consent-gated.');

  const provider = c.select(s.stt_provider, [...PROVIDERS], (v) => {
    const match = PROVIDERS.find((p) => p.value === v);
    if (match) void store.save({ stt_provider: match.value });
  });

  const consentBadge = c.statusBadge('warn', 'Consent required');
  if (s.stt_consent_accepted) consentBadge.classList.add('visually-hidden');
  const consentToggle = c.toggle(s.stt_consent_accepted, (v) => {
    void store.save({ stt_consent_accepted: v })
      .then((merged) => {
        consentBadge.classList.toggle('visually-hidden', merged.stt_consent_accepted);
      })
      .catch(() => undefined);
  });

  sec.append(
    c.row('Provider', provider,
      'API keys come from the environment — never from settings.'),
    c.row('Cloud consent', cluster(consentToggle, consentBadge),
      'Cloud recognition runs only after you accept its terms.'),
    c.row('Language hint',
      c.input(s.stt_language, (v) => {
        void store.save({ stt_language: v });
      }, { mono: true, placeholder: 'en' })),
  );
  root.append(sec);
}

export function register(): void {
  registerPage({ id: 'cloud', title: 'Cloud', nav: true, render });
}
