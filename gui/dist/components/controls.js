/** Ledger controls — rows, toggle, slider, input, textarea, select, hotkey chip.
 *
 *  House style: ledger rows (label left, control right, helper below) built
 *  from 1px hairlines and whitespace; ONE accent per view; every interactive
 *  element carries its ARIA + data-attributes so the nine micro-interactions
 *  attach automatically via initAll().
 *
 *  Cross-module contracts honoured here:
 *  - `data-menu` on select triggers (origin-menu owns open/close/keyboard;
 *    selection is delegated below so it works with or without the module).
 *  - `data-expand` + `data-expand-group` on expandable rows (expand.ts owns
 *    the height animation; the detail is rendered EAGERLY and keyed to the
 *    W4 carrier contract — aria-expanded plus .is-expanded — via the
 *    resting states in components.css + interactions/expand.css).
 *  - expand.ts should ignore clicks that originate inside interactive
 *    descendants (buttons, inputs, [role=switch], .menu) — controls legally
 *    live inside expandable rows. */
import { iconEl } from './icons.js';
/** The save path of every control below (W5-R7-F1): pages wire onChange
 *  straight to store.save, and a callback that RETURNS the save promise
 *  opts the control into revert-on-rejection. `onSaved` records the value
 *  as the new store-settled baseline; `onFailed` runs the guarded visual
 *  revert. The rejection is re-thrown after the revert so it stays
 *  UNHANDLED — the shell's save-failure toast (app.ts, unhandledrejection)
 *  keeps firing exactly as before. A callback that returns nothing (or a
 *  promise it already handled itself) is left alone: the page owns its
 *  failure handling. */
function trackSave(result, onSaved, onFailed) {
    if (!(result instanceof Promise))
        return; // page owns its failures
    result.then(onSaved, (err) => {
        onFailed();
        throw err; // keep the rejection unhandled: the failure toast still fires
    });
}
/** Keeps a collapsed expandable detail inert (untabbable) and flips it open
 *  when the state carrier changes. The W4 carrier contract: expand.ts
 *  drives aria-expanded (on the row itself for ledger rows, on the
 *  .tbl__disclose button for table rows) and co-sets .is-expanded on the
 *  row — those two are the REAL carriers this watcher reacts to (a
 *  .is-expanded flip always rides along with an aria-expanded mutation,
 *  so the attribute observer below sees every state change). expand.ts
 *  never sets .is-open; that class is this library's OWN initially-open
 *  signal (RowOptions.expandable.open — row() adds it at build time), kept
 *  in the check so the eager initial sync sees those rows open before
 *  expand.ts attaches. */
export function watchExpandState(trigger, detail) {
    const sync = () => {
        const open = trigger.getAttribute('aria-expanded') === 'true' ||
            trigger.classList.contains('is-open');
        if (open)
            detail.removeAttribute('inert');
        else
            detail.setAttribute('inert', '');
    };
    sync();
    const observer = new MutationObserver(sync);
    observer.observe(trigger, {
        attributes: true,
        attributeFilter: ['aria-expanded', 'class'],
    });
}
/* ================================ row ================================ */
/** Rows built without an explicit RowOptions.id — keeps every generated
 *  label id unique across re-renders. */
let rowSeq = 0;
/** The element a row label should name: the control itself when it is the
 *  interactive element (toggle switch, bare input), otherwise its first
 *  interactive descendant — the select's trigger button, the slider's
 *  native range input, the switch inside a control + badge cluster.
 *  Composite roots (div.select, div.slider) carry no role of their own, so
 *  the label must land on the inner control, not the wrapper. */
const NAMEABLE = 'button, input, select, textarea, a[href], ' +
    '[role="switch"], [role="slider"], [role="combobox"]';
function nameableEl(control) {
    if (control.matches(NAMEABLE))
        return control;
    return control.querySelector(NAMEABLE) ?? control;
}
export function row(label, control, helper, options) {
    const opts = options ?? {};
    const root = document.createElement('div');
    root.className = 'row';
    const labelEl = document.createElement('div');
    labelEl.className = 'row__label';
    // W1 finding 1 fix: EVERY row labels its control. The label block is a
    // div, not a <label>, so <label for> wiring cannot apply — the label
    // always gets an id and the control gets aria-labelledby pointing at it.
    // Without this, div-based switches (role=switch) expose an EMPTY
    // accessible name. An explicit aria-label / aria-labelledby on the
    // control always wins — never overwritten.
    //
    // A5: the label TEXT lives in its own span and the lwf-row-* id points at
    // THAT span — status badges appended into .row__label (privacy, cleanup)
    // sit outside the accessible name instead of polluting it
    // ("Log transcripts Not logged" → "Log transcripts").
    const labelText = document.createElement('span');
    labelText.className = 'row__label-text';
    labelText.textContent = label;
    labelText.id = `lwf-row-${opts.id ?? (rowSeq += 1)}`;
    labelEl.appendChild(labelText);
    const nameable = nameableEl(control);
    if (nameable.getAttribute('aria-label') === null &&
        nameable.getAttribute('aria-labelledby') === null) {
        nameable.setAttribute('aria-labelledby', labelText.id);
    }
    root.appendChild(labelEl);
    // for/id-style wiring for arbitrary controls (label div is not a <label>)
    if (opts.id !== undefined && control.id === '')
        control.id = opts.id;
    root.appendChild(control);
    if (opts.expandable !== undefined) {
        root.setAttribute('data-expand', '');
        root.setAttribute('data-expand-group', opts.id ?? 'default');
        root.setAttribute('role', 'button');
        root.tabIndex = 0;
        const open = opts.expandable.open === true;
        root.setAttribute('aria-expanded', open ? 'true' : 'false');
        if (open)
            root.classList.add('is-open');
        const chevron = document.createElement('span');
        chevron.className = 'row__chevron';
        chevron.setAttribute('aria-hidden', 'true');
        chevron.appendChild(iconEl('chevron-right'));
        root.appendChild(chevron);
    }
    if (helper !== undefined && helper !== '') {
        const helperEl = document.createElement('div');
        helperEl.className = 'row__helper';
        helperEl.textContent = helper;
        root.appendChild(helperEl);
    }
    if (opts.expandable !== undefined) {
        const detail = document.createElement('div');
        detail.className = 'row__detail';
        // Padding lives on the inner wrapper so a collapsed (height: 0,
        // overflow: hidden, border-box) detail is truly zero pixels tall while
        // expand.ts can still measure scrollHeight including padding.
        const inner = document.createElement('div');
        inner.className = 'row__detail-inner';
        inner.appendChild(opts.expandable.renderDetail()); // EAGER: content present
        detail.appendChild(inner);
        root.appendChild(detail);
        watchExpandState(root, detail);
    }
    return root;
}
/* =============================== toggle =============================== */
export function toggle(checked, onChange, options) {
    const opts = options ?? {};
    const root = document.createElement('div');
    root.className = 'toggle';
    root.setAttribute('role', 'switch');
    root.setAttribute('aria-checked', checked ? 'true' : 'false');
    root.tabIndex = 0;
    if (opts.id !== undefined)
        root.id = opts.id;
    // A7: an explicit name wins over the row label wiring (row() never
    // overwrites an aria-label it finds).
    if (opts.ariaLabel !== undefined)
        root.setAttribute('aria-label', opts.ariaLabel);
    const knob = document.createElement('span');
    knob.className = 'toggle__knob';
    knob.setAttribute('aria-hidden', 'true');
    root.appendChild(knob);
    // W5-R7-F1: `settled` mirrors the store's last confirmed value for this
    // switch (the initial render comes from the store; every successful save
    // keeps it in step), so a rejected save can revert the visual state to
    // the store's rolled-back value instead of keeping the failed flip.
    let settled = checked;
    const commit = () => {
        const next = root.getAttribute('aria-checked') !== 'true';
        root.setAttribute('aria-checked', next ? 'true' : 'false');
        trackSave(onChange(next), () => {
            settled = next;
        }, () => {
            // Identity guard: only revert when the switch still shows the
            // FAILED value — the user flipping it again in the meantime means
            // a newer value is pending and must not be clobbered.
            if (root.getAttribute('aria-checked') === (next ? 'true' : 'false')) {
                root.setAttribute('aria-checked', settled ? 'true' : 'false');
            }
        });
    };
    root.addEventListener('click', () => {
        if (root.getAttribute('aria-disabled') === 'true')
            return;
        commit();
    });
    root.addEventListener('keydown', (e) => {
        if (e.repeat)
            return; // commit once per press, not per auto-repeat
        if (e.key !== ' ' && e.key !== 'Enter')
            return;
        e.preventDefault(); // Space must not scroll the page
        if (root.getAttribute('aria-disabled') === 'true')
            return;
        commit();
    });
    if (opts.disabled) {
        root.setAttribute('aria-disabled', 'true');
        root.tabIndex = -1;
    }
    return root;
}
/* =============================== slider =============================== */
export function slider(value, min, max, step, onChange, options) {
    const opts = options ?? {};
    const root = document.createElement('div');
    root.className = 'slider';
    if (opts.disabled)
        root.setAttribute('aria-disabled', 'true');
    const body = document.createElement('div');
    body.className = 'slider__body';
    // Native input stays in the DOM, invisible but full-size: keyboard
    // semantics (arrows, Home/End, PageUp/Down) and touch dragging remain native.
    const input = document.createElement('input');
    input.type = 'range';
    input.className = 'slider__input';
    input.min = String(min);
    input.max = String(max);
    input.step = String(step);
    input.value = String(value);
    if (opts.id !== undefined)
        input.id = opts.id;
    if (opts.disabled)
        input.disabled = true;
    // A7: explicit name on the native input (the nameable element) wins over
    // row() label wiring.
    if (opts.ariaLabel !== undefined)
        input.setAttribute('aria-label', opts.ariaLabel);
    const visual = document.createElement('div');
    visual.className = 'slider__visual';
    visual.setAttribute('aria-hidden', 'true');
    const track = document.createElement('span');
    track.className = 'slider__track';
    const fill = document.createElement('span');
    fill.className = 'slider__fill';
    const grab = document.createElement('span');
    grab.className = 'slider__grab';
    visual.append(track, fill, grab);
    const readout = document.createElement('span');
    readout.className = 'slider__value';
    const paint = () => {
        const v = Number(input.value);
        const span = max - min;
        const pct = span > 0 ? ((v - min) / span) * 100 : 0;
        fill.style.width = `${pct}%`;
        grab.style.left = `${pct}%`;
        const text = opts.format ? opts.format(v) : String(v);
        readout.textContent = opts.unit !== undefined ? text + opts.unit : text;
    };
    // input → visuals only; change (release / keyboard commit) → onChange
    // W5-R7-F1: `settled` mirrors the store's last confirmed value; a
    // rejected save drags the thumb back to it, guarded the same way as the
    // toggle (never over a newer pending drag).
    let settled = value;
    const commit = () => {
        const next = Number(input.value);
        trackSave(onChange(next), () => {
            settled = next;
        }, () => {
            // Identity guard: only revert when the thumb still sits on the
            // failed value — the user moving it again means a newer value is
            // pending and must not be clobbered.
            if (Number(input.value) === next) {
                input.value = String(settled);
                paint();
            }
        });
    };
    input.addEventListener('input', paint);
    input.addEventListener('change', () => {
        paint();
        commit();
    });
    paint();
    body.append(input, visual);
    root.append(body, readout);
    return root;
}
/* ================================ input =============================== */
/* A bare <input>: there is no <label> element to pair with, so accessible
 *  naming is wired by row() post-hoc (aria-labelledby → the row label id);
 *  an explicit InputOptions.id + a hand-written <label for> also works. */
export function input(value, onChange, options) {
    const opts = options ?? {};
    const el = document.createElement('input');
    el.type = opts.type ?? 'text';
    el.className = opts.mono === true ? 'input input--mono' : 'input';
    el.value = value;
    el.style.width = opts.width ?? '220px';
    if (opts.placeholder !== undefined)
        el.placeholder = opts.placeholder;
    if (opts.id !== undefined)
        el.id = opts.id;
    // A7: an explicit name wins over row() label wiring.
    if (opts.ariaLabel !== undefined)
        el.setAttribute('aria-label', opts.ariaLabel);
    if (opts.disabled) {
        el.disabled = true;
        el.setAttribute('aria-disabled', 'true');
    }
    // commit on change (blur / Enter) — not on every keystroke.
    // W5-R7-F1: a rejected save restores the store-settled text, with the
    // same identity guard (never over a newer edit).
    let settled = value;
    el.addEventListener('change', () => {
        const next = el.value;
        trackSave(onChange(next), () => {
            settled = next;
        }, () => {
            if (el.value === next)
                el.value = settled;
        });
    });
    return el;
}
/* ============================== textarea ============================== */
/* Multi-line sibling of input(): the same hairline visual language
 * (border via --c-border, radius-sm, mono option, width option) with a
 * 96px min-height and vertical resize. Commits on change (blur), matching
 * input()'s contract. A bare <textarea> — naming is wired by row()
 * (aria-labelledby) or by TextareaOptions.id / .ariaLabel, same as input. */
export function textarea(value, onChange, options) {
    const opts = options ?? {};
    const el = document.createElement('textarea');
    el.className = opts.mono === true ? 'textarea textarea--mono' : 'textarea';
    el.value = value;
    el.style.width = opts.width ?? '220px';
    if (opts.rows !== undefined)
        el.rows = opts.rows; // min-height 96px floor still applies
    if (opts.placeholder !== undefined)
        el.placeholder = opts.placeholder;
    if (opts.id !== undefined)
        el.id = opts.id;
    if (opts.ariaLabel !== undefined)
        el.setAttribute('aria-label', opts.ariaLabel);
    if (opts.disabled) {
        el.disabled = true;
        el.setAttribute('aria-disabled', 'true');
    }
    // commit on change (blur) — not on every keystroke. W5-R7-F1: a rejected
    // save restores the store-settled text, guarded like input().
    let settled = value;
    el.addEventListener('change', () => {
        const next = el.value;
        trackSave(onChange(next), () => {
            settled = next;
        }, () => {
            if (el.value === next)
                el.value = settled;
        });
    });
    return el;
}
/* ================================ select ============================== */
/* Markup contract (origin-menu attaches on top of this):
     <div class="select">
       <button class="select__trigger" data-menu aria-haspopup="menu"
               aria-expanded="false" aria-controls="<panel-id>">
         <span class="select__label">…</span><span class="select__chevron">…</span>
       </button>
       <div class="menu" role="menu" id="<panel-id>">
         <button class="menu__item" role="menuitem" data-value="…">
           <span class="menu__check">✓12px</span><span class="menu__label">…</span>
         </button>…
       </div>
     </div>
   origin-menu owns open/close/keyboard/origin animation. Item clicks are
   delegated on the panel so selection works even before the module attaches;
   closing there (remove .is-open + aria-expanded) is idempotent with it. */
let selectSeq = 0;
export function select(value, options, onChange, controlOptions) {
    const copts = controlOptions ?? {};
    const root = document.createElement('div');
    root.className = 'select';
    const trigger = document.createElement('button');
    trigger.type = 'button';
    trigger.className = 'select__trigger';
    trigger.setAttribute('data-menu', '');
    trigger.setAttribute('aria-haspopup', 'menu');
    trigger.setAttribute('aria-expanded', 'false');
    const labelSpan = document.createElement('span');
    labelSpan.className = 'select__label';
    const chevron = document.createElement('span');
    chevron.className = 'select__chevron';
    chevron.setAttribute('aria-hidden', 'true');
    chevron.appendChild(iconEl('chevron-down'));
    const panel = document.createElement('div');
    panel.className = 'menu';
    panel.setAttribute('role', 'menu');
    panel.id = copts.id !== undefined ? `${copts.id}-menu` : `select-menu-${(selectSeq += 1)}`;
    trigger.setAttribute('aria-controls', panel.id);
    const items = [];
    const apply = (v) => {
        root.dataset.value = v;
        const opt = options.find((o) => o.value === v);
        labelSpan.textContent = opt ? opt.label : v; // raw value if unknown
        for (const item of items) {
            item.classList.toggle('is-active', item.dataset.value === v);
        }
    };
    for (const opt of options) {
        const item = document.createElement('button');
        item.type = 'button';
        item.className = 'menu__item';
        item.setAttribute('role', 'menuitem');
        item.dataset.value = opt.value;
        const check = document.createElement('span');
        check.className = 'menu__check';
        check.setAttribute('aria-hidden', 'true');
        check.appendChild(iconEl('check'));
        const text = document.createElement('span');
        text.className = 'menu__label';
        text.textContent = opt.label;
        item.append(check, text);
        if (copts.disabled)
            item.setAttribute('aria-disabled', 'true');
        items.push(item);
        panel.appendChild(item);
    }
    // Delegated selection — fires with or without origin-menu attached.
    // W5-R7-F1: `settled` mirrors the store's last confirmed pick; a rejected
    // save restores it (guarded — never over a newer pick).
    let settled = value;
    panel.addEventListener('click', (e) => {
        const target = e.target;
        if (!(target instanceof Element))
            return;
        const item = target.closest('.menu__item');
        if (!(item instanceof HTMLElement))
            return; // dataset lives on HTMLElement
        const v = item.dataset.value;
        if (v === undefined)
            return;
        apply(v);
        trigger.setAttribute('aria-expanded', 'false');
        panel.classList.remove('is-open'); // no-op when the module already closed it
        trackSave(onChange(v), () => {
            settled = v;
        }, () => {
            if (root.dataset.value === v)
                apply(settled);
        });
    });
    apply(value);
    if (copts.id !== undefined)
        trigger.id = copts.id;
    // A7: an explicit name on the trigger takes precedence — row() sees the
    // aria-label and skips its aria-labelledby wiring (it never overwrites).
    if (copts.ariaLabel !== undefined)
        trigger.setAttribute('aria-label', copts.ariaLabel);
    if (copts.disabled) {
        trigger.disabled = true;
        trigger.setAttribute('aria-disabled', 'true');
    }
    trigger.append(labelSpan, chevron);
    root.append(trigger, panel);
    return root;
}
/* ============================= hotkey chip ============================ */
export function hotkeyChip(keys) {
    const root = document.createElement('kbd');
    root.className = 'hotkey';
    root.setAttribute('aria-label', keys);
    const parts = keys
        .split('+')
        .map((k) => k.trim())
        .filter((k) => k.length > 0);
    if (parts.length === 0) {
        root.textContent = keys; // degenerate input: render as-is, never throw
        return root;
    }
    parts.forEach((k, i) => {
        if (i > 0) {
            const sep = document.createElement('span');
            sep.className = 'hotkey__sep';
            sep.setAttribute('aria-hidden', 'true');
            sep.textContent = '+';
            root.appendChild(sep);
        }
        const key = document.createElement('span');
        key.className = 'hotkey__key';
        key.textContent = k;
        root.appendChild(key);
    });
    return root;
}
