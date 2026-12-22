/** Component library barrel. WAVE-A PLACEHOLDER — the components agent
 *  implements the real library (button/controls/menu/table/badge/icons)
 *  and keeps these exact exports. Pages import { c } from here. */

import type { Components } from './types.js';

function notImplemented(name: string): never {
  throw new Error(`components not implemented yet: ${name} (Wave A)`);
}

export const c: Components = {
  button: (label, onClick, options) => notImplemented('button'),
  iconButton: (iconId, ariaLabel, onClick, options) => notImplemented('iconButton'),
  row: (label, control, helper, options) => notImplemented('row'),
  toggle: (checked, onChange, options) => notImplemented('toggle'),
  slider: (value, min, max, step, onChange, options) => notImplemented('slider'),
  input: (value, onChange, options) => notImplemented('input'),
  select: (value, options, onChange, controlOptions) => notImplemented('select'),
  statusBadge: (kind, word) => notImplemented('statusBadge'),
  table: (columns, rows) => notImplemented('table'),
  section: (title, lead) => notImplemented('section'),
  hotkeyChip: (keys) => notImplemented('hotkeyChip'),
  emptyState: (iconId, title, hint, actionLabel, onAction) => notImplemented('emptyState'),
};
