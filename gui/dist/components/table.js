/** Hairline table — `.tbl`. Structure comes from 1px horizontal hairlines:
 *  no filled cells, no zebra, no shadows. Mono columns, right alignment and
 *  widths come from the column specs.
 *
 *  EXPAND CONTRACT (for the interactions agent, expand.ts):
 *  - An expandable row is
 *      <tr data-expand data-expand-group="table" role="button" tabindex="0"
 *          aria-expanded="false"> …last cell holds a .row__chevron… </tr>
 *  - Its detail lives in the FOLLOWING sibling row:
 *      <tr class="row-detail"><td colspan=N>
 *        <div class="row__detail"><div class="row__detail-inner">…</div></div>
 *      </td></tr>
 *    expand.ts must look for `.row__detail` inside the [data-expand] element
 *    OR in its next sibling row (tr.row-detail) and animate that container's
 *    height in place. The detail is rendered EAGERLY — content is present
 *    before any init pass.
 *  - Collapsed rest state (height 0 + overflow hidden + inert) and the open
 *    endpoints (aria-expanded="true" or .is-open → height auto) live in
 *    styles/components.css; `watchExpandState` (controls.ts) flips [inert]
 *    when either state carrier changes.
 *  - expand.ts should ignore clicks that originate inside interactive
 *    descendants of a row (buttons, inputs, links, .menu). */
import { iconEl } from './icons.js';
import { watchExpandState } from './controls.js';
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
        headRow.appendChild(th);
    }
    thead.appendChild(headRow);
    const tbody = document.createElement('tbody');
    for (const data of rows) {
        const tr = document.createElement('tr');
        if (data.expandDetail !== undefined) {
            tr.setAttribute('data-expand', '');
            tr.setAttribute('data-expand-group', 'table');
            tr.setAttribute('role', 'button');
            tr.tabIndex = 0;
            tr.setAttribute('aria-expanded', 'false');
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
            const chevron = document.createElement('span');
            chevron.className = 'row__chevron';
            chevron.setAttribute('aria-hidden', 'true');
            chevron.appendChild(iconEl('chevron-right'));
            const lastCell = tr.cells[tr.cells.length - 1];
            if (lastCell !== undefined)
                lastCell.appendChild(chevron);
            // Detail in a following sibling row — see the contract above.
            const detailTr = document.createElement('tr');
            detailTr.className = 'row-detail';
            const td = document.createElement('td');
            td.colSpan = Math.max(columns.length, 1);
            const detail = document.createElement('div');
            detail.className = 'row__detail';
            const inner = document.createElement('div');
            inner.className = 'row__detail-inner';
            inner.appendChild(data.expandDetail()); // EAGER: content present
            detail.appendChild(inner);
            td.appendChild(detail);
            detailTr.appendChild(td);
            watchExpandState(tr, detailTr);
            tbody.append(tr, detailTr);
        }
        else {
            tbody.appendChild(tr);
        }
    }
    root.append(thead, tbody);
    return root;
}
