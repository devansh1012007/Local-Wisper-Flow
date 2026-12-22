/** Buttons — `.btn` + variant modifiers. Hairline language: quiet controls,
 *  ONE accent action per view. Variants:
 *    primary — accent fill, deliberately NOT magnetic (primary actions stay
 *              stable); press feedback is a 1px settle via :active
 *    ghost   — transparent, text-tinted, magnetic; hover = accent-soft wash
 *    quiet   — transparent with a 1px hairline outline, magnetic
 *
 *  iconButton renders its icon inside a `data-icon-swap` host carrying
 *  `data-icon-state` so crossfade-icon can swap states later (mic → listening
 *  → done) via setIconState(). */

import { iconEl } from './icons.js';
import type { ButtonOptions } from './types.js';

function applyVariant(el: HTMLButtonElement, variant: ButtonOptions['variant']): void {
  const v = variant ?? 'ghost'; // house default: the quiet, text-tinted action
  el.className = `btn btn--${v}`;
  if (v !== 'primary') el.setAttribute('data-magnetic', ''); // primary stays put
}

function applyCommon(
  el: HTMLButtonElement,
  onClick: () => void,
  options: ButtonOptions | undefined,
): void {
  const opts = options ?? {};
  el.type = 'button';
  if (opts.className) el.className = `${el.className} ${opts.className}`;
  if (opts.ariaLabel) el.setAttribute('aria-label', opts.ariaLabel);
  if (opts.disabled) {
    el.disabled = true;
    el.setAttribute('aria-disabled', 'true');
  }
  el.addEventListener('click', () => {
    if (el.disabled || el.getAttribute('aria-disabled') === 'true') return;
    onClick();
  });
}

export function button(
  label: string,
  onClick: () => void,
  options?: ButtonOptions,
): HTMLButtonElement {
  const el = document.createElement('button');
  applyVariant(el, options?.variant);
  if (options?.icon !== undefined) {
    const host = document.createElement('span');
    host.className = 'btn__icon';
    host.setAttribute('aria-hidden', 'true');
    host.appendChild(iconEl(options.icon));
    el.appendChild(host);
  }
  const text = document.createElement('span');
  text.className = 'btn__label';
  text.textContent = label;
  el.appendChild(text);
  if (options?.iconRight !== undefined) {
    const host = document.createElement('span');
    host.className = 'btn__icon';
    host.setAttribute('aria-hidden', 'true');
    host.appendChild(iconEl(options.iconRight));
    el.appendChild(host);
  }
  applyCommon(el, onClick, options);
  return el;
}

export function iconButton(
  iconId: string,
  ariaLabel: string,
  onClick: () => void,
  options?: ButtonOptions,
): HTMLButtonElement {
  const el = document.createElement('button');
  applyVariant(el, options?.variant);
  el.classList.add('btn--icon'); // square: width = control height
  el.setAttribute('aria-label', ariaLabel);
  // crossfade-icon host: the current state travels with the element
  const host = document.createElement('span');
  host.className = 'btn__icon';
  host.setAttribute('data-icon-swap', '');
  host.setAttribute('data-icon-state', iconId);
  host.setAttribute('aria-hidden', 'true');
  host.appendChild(iconEl(iconId));
  el.appendChild(host);
  applyCommon(el, onClick, options);
  return el;
}
