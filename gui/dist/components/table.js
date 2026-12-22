/** Hairline table — `.tbl`. Structure comes from 1px horizontal hairlines:
 *  no filled cells, no zebra, no shadows. Mono columns, right alignment and
 *  widths come from the column specs.
 *
 *  EXPAND CONTRACT (for the interactions agent, expand.ts):
 *  - An expandable row is
 *      <tr data-expand data-expand-group="table"> …cells… last cell holds
 *        <button class="tbl__disclose" aria-expanded="false"
 *                aria-controls="<detail-id>"
 *                aria-label="Details for <first-cell text, clipped>" (or the
 *                generic "Toggle row details" when no first-cell label
 *                exists — see detailAriaLabel)>
 *          <span class="row__chevron">…chevron svg…</span>
 *        </button> </tr>
 *    The tr KEEPS native row semantics (A2): NO role=button, NO tabindex,
 *    NO aria-expanded on it — a button role on a tr destroys table semantics
 *    for screen readers (rows announced as plain buttons, headers orphaned).
 *    The disclosure <button> is the sole focus stop and the aria-expanded
 *    carrier; expand.ts toggles on tr clicks AND on .tbl__disclose clicks,
 *    and manages aria-expanded on that button.
 *  - Its detail lives in the FOLLOWING sibling row:
 *      <tr class="row-detail"><td colspan=N>
 *        <div class="row__detail" id="<detail-id>">
 *          <div class="row__detail-inner">…</div></div>
 *      </td></tr>
 *    The detail div's id matches the disclose button's aria-controls.
 *    expand.ts must look for `.row__detail` inside the [data-expand] element
 *    OR in its next sibling row (tr.row-detail) and animate that container's
 *    height in place. The detail is rendered EAGERLY — content is present
 *    before any init pass.
 *  - Collapsed rest state (height 0 + overflow hidden + inert) and the open
 *    endpoints live in styles/components.css + styles/interactions/expand.css;
 *    `watchExpandState` (controls.ts) watches the DISCLOSE BUTTON (aria lives
 *    there) and flips [inert] on the detail row when it changes.
 *  - expand.ts should ignore tr clicks that originate inside interactive
 *    descendants of a row (the disclose button owns its own click, as do any
 *    buttons, inputs, links, .menu that legally live in a cell). */
import { iconEl } from './icons.js';
import { watchExpandState } from './controls.js';
/** Detail ids for the disclose buttons' aria-controls — unique across
 *  re-renders (table.ts builds fresh DOM every paint). */
let tableSeq = 0;
/** W5-R6-F5: the disclose button's accessible name is row-specific — the
 *  first cell's text, clipped — so eight rows are not all announced as the
 *  same "Toggle row details". aria only: the visible chevron never
 *  changes. Falls back to the generic label when no usable first-cell text
 *  exists (empty cells, no columns). */
const DETAIL_LABEL_MAX = 40;
function detailAriaLabel(columns, data) {
    const firstKey = columns[0]?.key;
    const raw = firstKey === undefined ? '' : (data.cells[firstKey] ?? '');
    const label = raw.trim();
    if (label === '')
        return 'Toggle row details';
    const clipped = label.length > DETAIL_LABEL_MAX
        ? `${label.slice(0, DETAIL_LABEL_MAX)}…`
        : label;
    return `Details for ${clipped}`;
}
export function table(columns, rows) {
    const root = document.createElement('table');
    root.className = 'tbl';
    // Empty ledger: a single muted line, no header, no hairlines.
    // (The frozen contract returns HTMLTableElement, so the line is wrapped in
    // a borderless table; visually and semantically it is just the line.)
    if (rows.length === 0) {
        root.classList.add('tbl--empty');
        const tbody = document.createElement('tbody');
        const tr = document.createElement('tr');
        const td = document.createElement('td');
        td.colSpan = Math.max(columns.length, 1);
        const line = document.createElement('div');
        line.className = 'tbl__empty';
        line.textContent = 'No entries yet.';
        td.appendChild(line);
        tr.appendChild(td);
        tbody.appendChild(tr);
        root.appendChild(tbody);
        return root;
    }
    const thead = document.createElement('thead');
    const headRow = document.createElement('tr');
    for (const col of columns) {
        const th = document.createElement('th');
        th.className = 'tbl__th';
        if (col.align === 'right')
            th.classList.add('tbl__th--right');
        if (col.mono === true)
            th.classList.add('tbl__mono');
        if (col.width !== undefined)
            th.style.width = col.width;
        th.textContent = col.label;
        if (col.label === '') {
            // C2-A14: an empty label marks the purely-visual affordance column
            // (the disclose chevron). A blank header announces nothing and leaves
            // the column unnamed — hide it from the a11y tree; title for hover.
            th.setAttribute('aria-hidden', 'true');
            th.title = 'Details';
        }
        headRow.appendChild(th);
    }
    thead.appendChild(headRow);
    const tbody = document.createElement('tbody');
    for (const data of rows) {
        const tr = document.createElement('tr');
        if (data.expandDetail !== undefined) {
            // A2: keep native <tr> semantics — no role, no tabindex, no
            // aria-expanded here. The disclosure affordance is the real <button>
            // added to the last cell below; expand.ts keeps handling row clicks
            // and manages aria-expanded on that button.
            tr.setAttribute('data-expand', '');
            tr.setAttribute('data-expand-group', 'table');
        }
        for (const col of columns) {
            const td = document.createElement('td');
            td.className = 'tbl__td';
            if (col.align === 'right')
                td.classList.add('tbl__td--right');
            if (col.mono === true)
                td.classList.add('tbl__mono');
            td.textContent = data.cells[col.key] ?? '';
            tr.appendChild(td);
        }
        if (data.expandDetail !== undefined) {
            // A2: a REAL disclosure button in the last cell — the sole focus stop
            // and the aria-expanded carrier (expand.ts manages it). The chevron
            // keeps .row__chevron so the existing rotation selectors (descendant
            // selectors under the row / inside the button) still match it.
            const detailId = `lwf-tbl-detail-${(tableSeq += 1)}`;
            const disclose = document.createElement('button');
            disclose.type = 'button';
            disclose.className = 'tbl__disclose';
            disclose.setAttribute('aria-expanded', 'false');
            disclose.setAttribute('aria-controls', detailId);
            disclose.setAttribute('aria-label', detailAriaLabel(columns, data));
            const chevron = document.createElement('span');
            chevron.className = 'row__chevron';
            chevron.setAttribute('aria-hidden', 'true');
            chevron.appendChild(iconEl('chevron-right'));
            disclose.appendChild(chevron);
            const lastCell = tr.cells[tr.cells.length - 1];
            if (lastCell !== undefined)
                lastCell.appendChild(disclose);
            // Detail in a following sibling row — see the contract above.
            const detailTr = document.createElement('tr');
            detailTr.className = 'row-detail';
            const td = document.createElement('td');
            td.colSpan = Math.max(columns.length, 1);
            const detail = document.createElement('div');
            detail.className = 'row__detail';
            detail.id = detailId; // matches the disclose button's aria-controls
            const inner = document.createElement('div');
            inner.className = 'row__detail-inner';
            inner.appendChild(data.expandDetail()); // EAGER: content present
            detail.appendChild(inner);
            td.appendChild(detail);
            detailTr.appendChild(td);
            watchExpandState(disclose, detailTr); // aria-expanded lives on the button
            tbody.append(tr, detailTr);
        }
        else {
            tbody.appendChild(tr);
        }
    }
    root.append(thead, tbody);
    return root;
}
