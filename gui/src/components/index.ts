/** Component library barrel. Pages import everything from here:
 *    import { c, icon, iconEl } from './components/index.js';
 *  The `c` shape is FROZEN (types.ts) — signatures never change positionally;
 *  variants are added as options fields only. */

import { button, iconButton } from './button.js';
import { row, toggle, slider, input, textarea, select, hotkeyChip } from './controls.js';
import { table } from './table.js';
import { statusBadge, section, emptyState } from './badge.js';
import { icon, iconEl } from './icons.js';
import type { Components } from './types.js';

export const c: Components = {
  button,
  iconButton,
  row,
  toggle,
  slider,
  input,
  textarea,
  select,
  statusBadge,
  table,
  section,
  hotkeyChip,
  emptyState,
};

export { icon, iconEl };
export type {
  ButtonOptions,
  RowOptions,
  ExpandableOptions,
  ControlOptions,
  SliderOptions,
  InputOptions,
  TextareaOptions,
  SelectOption,
  TableColumn,
  TableRowData,
  Components,
  CommitHandler,
} from './types.js';
