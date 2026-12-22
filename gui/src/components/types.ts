/** Component library CONTRACT — types only. `components/*.ts` implements
 *  these; `pages/` consumes them. Signatures are FROZEN — if you need a
 *  variant, add an options field, never a new positional parameter.
 *
 *  Every component returns an HTMLElement the page appends; every component
 *  already carries its ARIA (role, aria-*) and its data-attributes so the
 *  nine micro-interactions attach automatically (data-magnetic on buttons,
 *  data-menu on selects, data-icon-swap on icon buttons, data-expand on
 *  expandable rows).
 */

export interface ButtonOptions {
  /** "primary" (accent fill) | "ghost" (quiet, text-tinted) | "quiet" (hairline outline) */
  variant?: 'primary' | 'ghost' | 'quiet';
  icon?: string; // icon id from components/icons.ts (crossfade-capable)
  iconRight?: string;
  disabled?: boolean;
  ariaLabel?: string;
  className?: string;
}

export interface RowOptions {
  id?: string; // sets for/id wiring
  expandable?: ExpandableOptions; // enables data-expand (expand-the-same-element)
}

export interface ExpandableOptions {
  /** detail rendered inside the expanded area of the SAME element */
  renderDetail: () => HTMLElement;
  open?: boolean;
}

export interface ControlOptions {
  id?: string;
  disabled?: boolean;
  /** Explicit accessible name (A7). Takes precedence over row() label
   *  wiring — row() never overwrites an explicit aria-label. */
  ariaLabel?: string;
}

export interface SliderOptions extends ControlOptions {
  format?: (v: number) => string; // right-aligned value readout
  unit?: string;
}

export interface InputOptions extends ControlOptions {
  placeholder?: string;
  type?: 'text' | 'number' | 'password';
  width?: string; // CSS width, default 220px
  mono?: boolean;
}

export interface TextareaOptions extends ControlOptions {
  placeholder?: string;
  width?: string; // CSS width, default 220px
  mono?: boolean;
  /** Explicit height in text rows; min-height 96px applies either way. */
  rows?: number;
}

export interface SelectOption {
  value: string;
  label: string;
}

export interface TableColumn {
  key: string;
  label: string;
  width?: string;
  align?: 'left' | 'right';
  mono?: boolean;
}

export interface TableRowData {
  id: string;
  cells: Record<string, string>;
  /** enables data-expand: clicking the row expands it in place */
  expandDetail?: () => HTMLElement;
}

/** The frozen component API (implemented by components/*.ts). */
export interface Components {
  button(label: string, onClick: () => void, options?: ButtonOptions): HTMLButtonElement;
  iconButton(iconId: string, ariaLabel: string, onClick: () => void, options?: ButtonOptions): HTMLButtonElement;
  row(label: string, control: HTMLElement, helper?: string, options?: RowOptions): HTMLDivElement;
  toggle(checked: boolean, onChange: (v: boolean) => void, options?: ControlOptions): HTMLDivElement;
  slider(value: number, min: number, max: number, step: number, onChange: (v: number) => void, options?: SliderOptions): HTMLDivElement;
  input(value: string, onChange: (v: string) => void, options?: InputOptions): HTMLInputElement;
  textarea(value: string, onChange: (v: string) => void, options?: TextareaOptions): HTMLTextAreaElement;
  select(value: string, options: SelectOption[], onChange: (v: string) => void, controlOptions?: ControlOptions): HTMLDivElement;
  statusBadge(kind: 'ok' | 'warn' | 'err' | 'idle' | 'accent', word: string): HTMLSpanElement;
  table(columns: TableColumn[], rows: TableRowData[]): HTMLTableElement;
  section(title: string, lead?: string): HTMLElement;
  hotkeyChip(keys: string): HTMLElement;
  emptyState(iconId: string, title: string, hint: string, actionLabel?: string, onAction?: () => void): HTMLElement;
}
