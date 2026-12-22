/** About — version, engine, license, repository and the redesign note.
 *  Owner: W2-B4. All rows are read-only mirrors; the two actions open the
 *  theme gallery (themes.html — a real page navigation, not a route) and the
 *  interaction playground (a hash route, #/playground). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';

const REPO_URL = 'https://github.com/devansh1012007/Local-Wisper-Flow';
const LICENSE_URL = 'https://github.com/devansh1012007/Local-Wisper-Flow/blob/main/LICENSE';

/** A plain read-only row value. */
function textValue(text: string): HTMLSpanElement {
  const el = document.createElement('span');
  el.textContent = text;
  return el;
}

/** A read-only row value in the mono face (version strings). */
function monoValue(text: string): HTMLSpanElement {
  const el = textValue(text);
  el.className = 'about-value--mono';
  return el;
}

/** An external link — accent by default (base.css), underlined on hover
 *  (about.css); always target=_blank + rel=noopener. */
function extLink(text: string, href: string): HTMLAnchorElement {
  const a = document.createElement('a');
  a.href = href;
  a.target = '_blank';
  a.rel = 'noopener';
  a.textContent = text;
  return a;
}

/** Two values sharing one control slot (License: MIT + link). */
function inline(...els: HTMLElement[]): HTMLElement {
  const wrap = document.createElement('span');
  wrap.className = 'about-inline';
  wrap.append(...els);
  return wrap;
}

function render(root: HTMLElement): void {
  const sec = c.section(
    'About Local WisperFlow',
    'Press-to-talk voice dictation. Whisper speech-to-text and an optional local LLM run on this machine; text lands in whatever app you are typing in.',
  );
  sec.classList.add('about-page');
  sec.setAttribute('data-reveal', '');

  sec.append(
    c.row('App', textValue('Local WisperFlow')),
    // Version hardcoded by design (W5-R4-F14): the bridge has no version command yet — read from the host once one is added to HostBridge (settings/types.ts).
    c.row('Version', monoValue('0.1.0 (web preview)')),
    c.row(
      'GUI',
      textValue('Web front-end — HTML, CSS, TypeScript'),
      'This preview runs in a browser; the Windows app hosts it in WebView2',
    ),
    c.row('Engine', textValue('C++17 · whisper.cpp · llama.cpp · gRPC')),
    c.row('License', inline(textValue('MIT'), extLink('View LICENSE', LICENSE_URL))),
    c.row('Repository', extLink('github.com/devansh1012007/Local-Wisper-Flow', REPO_URL)),
  );
  root.append(sec);

  const redesign = c.section('The redesign');
  redesign.classList.add('about-page');
  redesign.setAttribute('data-reveal', '');
  redesign.setAttribute('data-reveal-delay', '1');
  const note = document.createElement('p');
  note.className = 'about-note';
  note.textContent =
    'The GUI moved from Dear ImGui to a web front-end: HTML, CSS and TypeScript ' +
    'with zero runtime dependencies, 20 color-only themes and nine micro-interactions. ' +
    'The old Dear ImGui tree stays frozen pending the Windows revival (QUESTIONS #12). ' +
    'The theme gallery shows every color scheme side by side; the interaction ' +
    'playground demos all nine micro-interactions.';
  const actions = document.createElement('div');
  actions.className = 'about-actions';
  actions.append(
    c.button('Theme gallery', () => {
      window.location.href = 'themes.html';
    }, { variant: 'ghost', icon: 'settings' }),
    c.button('Interaction playground', () => {
      location.hash = '#/playground';
    }, { variant: 'ghost', icon: 'settings' }),
  );
  redesign.append(note, actions);
  root.append(redesign);
}

export function register(): void {
  registerPage({ id: 'about', title: 'About', nav: true, render });
}
