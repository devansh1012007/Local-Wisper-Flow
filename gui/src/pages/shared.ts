/** Shared page helpers — code used by more than one page under src/pages/.
 *  Pages never import each other; anything two pages both need lands here
 *  instead, so there is exactly ONE implementation to keep honest.
 *  Owner: list-pages fixer (W4-D5). */

/** ISO timestamp → local HH:MM (24h, zero-padded); bad input passes through.
 *
 *  THE one time formatter for the list pages (History rows, Home recent
 *  list). The zero-padded 24h form is chosen over toLocaleTimeString
 *  deliberately: it is deterministic and locale-independent — identical in
 *  every locale the host machine may carry (a locale-formatted list would
 *  render differently per user and re-introduce the divergence this
 *  helper exists to remove) — and it is fixed-width, so the tabular-nums
 *  ledger columns never reflow. */
export function fmtTime(iso: string): string {
  const d = new Date(iso);
  if (Number.isNaN(d.getTime())) return iso;
  const hh = String(d.getHours()).padStart(2, '0');
  const mm = String(d.getMinutes()).padStart(2, '0');
  return `${hh}:${mm}`;
}

/** Wrap a Text cell's raw text node in an ellipsis clip (`.cell-clip`).
 *  The row chevron lives in the SAME last cell (c.table contract), so the
 *  clip must reserve its width — a td-level overflow would swallow it. */
export function clipTextCell(td: HTMLTableCellElement): void {
  const first = td.firstChild;
  if (first === null || first.nodeType !== Node.TEXT_NODE) return;
  const clip = document.createElement('span');
  clip.className = 'cell-clip';
  td.insertBefore(clip, first);
  clip.appendChild(first);
}
