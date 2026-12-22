/** Status, sections and empty states — the quiet parts of the Hairline
 *  language: structure from hairlines + whitespace + typographic scale.
 *
 *  Status is NEVER color alone: the 8px square always ships with its word. */

import { iconEl } from './icons.js';
import { button } from './button.js';

export function statusBadge(
  kind: 'ok' | 'warn' | 'err' | 'idle' | 'accent',
  word: string,
): HTMLSpanElement {
  const root = document.createElement('span');
  root.className = `status status--${kind}`;
  const dot = document.createElement('span');
  dot.className = 'status__dot';
  dot.setAttribute('aria-hidden', 'true'); // the word carries the meaning
  const label = document.createElement('span');
  label.className = 'status__word';
  label.textContent = word;
  root.append(dot, label);
  return root;
}

export function section(title: string, lead?: string): HTMLElement {
  const root = document.createElement('header');
  root.className = 'section';
  const h = document.createElement('h2');
  h.className = 'section__title';
  h.textContent = title;
  root.appendChild(h);
  if (lead !== undefined && lead !== '') {
    const p = document.createElement('p');
    p.className = 'section__lead';
    p.textContent = lead;
    root.appendChild(p);
  }
  return root;
}

export function emptyState(
  iconId: string,
  title: string,
  hint: string,
  actionLabel?: string,
  onAction?: () => void,
): HTMLElement {
  const root = document.createElement('div');
  root.className = 'empty';

  const iconHost = document.createElement('span');
  iconHost.className = 'empty__icon';
  iconHost.setAttribute('aria-hidden', 'true');
  iconHost.appendChild(iconEl(iconId)); // 20px glyph, upsized to 24 via CSS
  root.appendChild(iconHost);

  const h = document.createElement('h3');
  h.className = 'empty__title';
  h.textContent = title;
  root.appendChild(h);

  const p = document.createElement('p');
  p.className = 'empty__hint';
  p.textContent = hint;
  root.appendChild(p);

  // Quiet action: a ghost button stays within the one-accent rule (the
  // primary variant is reserved for the page's single accent action).
  if (actionLabel !== undefined) {
    root.appendChild(button(actionLabel, onAction ?? (() => {}), { variant: 'ghost' }));
  }
  return root;
}
