/** Component library barrel. Pages import everything from here:
 *    import { c, icon, iconEl, openMenuAt } from './components/index.js';
 *  The `c` shape is FROZEN (types.ts) — signatures never change positionally;
 *  variants are added as options fields only. */

import { button, iconButton } from './button.js';
import { row, toggle, slider, input, select, hotkeyChip } from './controls.js';
import { table } from './table.js';
import { statusBadge, section, emptyState } from './badge.js';
import { icon, iconEl } from './icons.js';
import { openMenuAt } from './menu.js';
import type { Components } from './types.js';

export const c: Components = {
  button,
  iconButton,
  row,
  toggle,
  slider,
  input,
  select,
  statusBadge,
  table,
  section,
  hotkeyChip,
  emptyState,
};

export { icon, iconEl, openMenuAt };
export type { MenuSpec } from './menu.js';
export type {
  ButtonOptions,
  RowOptions,
  ExpandableOptions,
  ControlOptions,
  SliderOptions,
  InputOptions,
  SelectOption,
  TableColumn,
  TableRowData,
  Components,
} from './types.js';
