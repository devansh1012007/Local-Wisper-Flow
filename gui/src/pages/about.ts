/** About — version, license, repository (working skeleton; Wave B deepens). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';

function textValue(text: string): HTMLSpanElement {
  const s = document.createElement('span');
  s.textContent = text;
  return s;
}

function render(root: HTMLElement): void {
  const sec = c.section('About', 'Local-first dictation for Windows.');
  const repo = document.createElement('a');
  repo.href = 'https://github.com/devansh1012007/Local-Wisper-Flow';
  repo.target = '_blank';
  repo.rel = 'noopener';
  repo.textContent = 'github.com/devansh1012007/Local-Wisper-Flow';
  sec.append(
    c.row('App', textValue('Local WisperFlow')),
    c.row('Version', textValue('0.1.0 (web preview)')),
    c.row('License', textValue('MIT')),
    c.row('Repository', repo),
  );
  root.append(sec);
}

export function register(): void {
  registerPage({ id: 'about', title: 'About', nav: true, render });
}
