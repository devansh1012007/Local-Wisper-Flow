/** Insights — usage patterns drawn from local history. Owner: W2-B6.
 *
 *  DATA HONESTY: every plotted number comes from the host — today's counters
 *  from the stats event, the 7-day chart / app totals / longest dictation
 *  from getHistory(50). The mock host serves 8 demo entries over ~3 days, so
 *  the chart honestly shows 3-4 filled days and 3-4 empty stub days; no
 *  series is invented. Sections reveal on entry with a 0-3 step stagger
 *  (reveal-mask contract). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store, hostEvents } from '../settings/store.js';
import { skeletonHandoff, initAll } from '../interactions/index.js';
import type { DayStats, HistoryEntry } from '../settings/types.js';

/* ---- module state -------------------------------------------------------- */

/** Stats subscription from the previous render (cleaned at render top). */
let unsubStats: (() => void) | null = null;
/** Forced finisher for a pending first-stats wait (cleaned at render top). */
let cancelStatsWait: (() => void) | null = null;

/* ---- small helpers ------------------------------------------------------- */

/** Sections reveal on entry; delay 0-3 → 0/90/180/270ms stagger. */
function reveal(el: HTMLElement, delay: 0 | 1 | 2 | 3): HTMLElement {
  el.setAttribute('data-reveal', '');
  if (delay > 0) el.setAttribute('data-reveal-delay', String(delay));
  return el;
}

function statValue(): HTMLSpanElement {
  const s = document.createElement('span');
  s.className = 'insights-stat-value';
  s.textContent = '0';
  return s;
}

/* ---- history math (real host numbers only) -------------------------------- */

/** One day bucket: the local calendar day and the words dictated in it. */
interface DayWords {
  date: Date;
  words: number;
}

/** Local-calendar-day key — the chart shows local days, never UTC. */
function dayKey(d: Date): string {
  return `${d.getFullYear()}-${d.getMonth()}-${d.getDate()}`;
}

/** Group history into the last 7 local days, oldest first. Days without
 *  entries keep words = 0 — they render as honest empty stubs, never gaps
 *  or invented numbers. */
function last7Days(entries: HistoryEntry[]): DayWords[] {
  const sums = new Map<string, number>();
  for (const e of entries) {
    const d = new Date(e.at);
    if (Number.isNaN(d.getTime())) continue; // skip malformed timestamps
    const key = dayKey(d);
    sums.set(key, (sums.get(key) ?? 0) + e.words);
  }
  const now = new Date();
  const out: DayWords[] = [];
  for (let i = 6; i >= 0; i--) {
    const date = new Date(now.getFullYear(), now.getMonth(), now.getDate() - i);
    out.push({ date, words: sums.get(dayKey(date)) ?? 0 });
  }
  return out;
}

/** App totals, most words first (ties alphabetical for a stable order). */
function appTotals(entries: HistoryEntry[]): Array<{ app: string; words: number }> {
  const sums = new Map<string, number>();
  for (const e of entries) sums.set(e.app, (sums.get(e.app) ?? 0) + e.words);
  return [...sums.entries()]
    .map(([app, words]) => ({ app, words }))
    .sort((a, b) => b.words - a.words || a.app.localeCompare(b.app));
}

/* ---- the 7-day bar chart (hand-rolled SVG, zero dependencies) ------------- */

const SVG_NS = 'http://www.w3.org/2000/svg';

function svgEl(tag: string, attrs: Record<string, string>): SVGElement {
  const el = document.createElementNS(SVG_NS, tag);
  for (const [k, v] of Object.entries(attrs)) el.setAttribute(k, v);
  return el;
}

/** Attribute-friendly number (two decimals at most). */
function num(n: number): string {
  return String(Math.round(n * 100) / 100);
}

function buildChartSvg(days: DayWords[]): SVGElement {
  const W = 560;
  const H = 160;
  const GAP = 8;
  const TOP = 16; // headroom for the value labels
  const AXIS_H = 18; // weekday label band under the baseline
  const baseY = H - AXIS_H; // the zero line
  const plotH = baseY - TOP;
  const slotW = (W - GAP * (days.length - 1)) / days.length;

  let max = 0;
  for (const d of days) max = Math.max(max, d.words);

  // Text alternative: the chart is role="img", so the seven real values ride
  // in the aria-label — a screen reader hears the data, not a nameless
  // graphic. Weekday names are spelled out (the axis shows single letters).
  const DAY_NAMES = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'];
  const series = days
    .map((d) => `${DAY_NAMES[d.date.getDay()] ?? ''} ${d.words}`)
    .join(', ');

  const svg = svgEl('svg', {
    viewBox: `0 0 ${W} ${H}`,
    preserveAspectRatio: 'xMidYMid meet',
    class: 'insights-chart__svg',
    role: 'img',
    'aria-label': `Words dictated per day, ${series} — from local history`,
  });

  // hairline track at zero
  svg.append(
    svgEl('line', {
      x1: '0',
      y1: String(baseY),
      x2: String(W),
      y2: String(baseY),
      class: 'insights-track',
    }),
  );

  const WEEKDAYS = ['S', 'M', 'T', 'W', 'T', 'F', 'S'];
  days.forEach((d, i) => {
    const x = i * (slotW + GAP);
    const cx = x + slotW / 2;
    if (d.words > 0) {
      // max >= d.words > 0 here, so the scale is well-defined; minimum 2px
      const h = Math.max(2, Math.round((d.words / max) * plotH));
      const y = baseY - h;
      svg.append(
        svgEl('rect', {
          x: num(x),
          y: String(y),
          width: num(slotW),
          height: String(h),
          rx: '2',
          class: 'insights-bar',
        }),
      );
      const label = svgEl('text', {
        x: num(cx),
        y: String(y - 4),
        'text-anchor': 'middle',
        class: 'insights-value',
      });
      label.textContent = String(d.words);
      svg.append(label);
    } else {
      // honest empty day: a 2px hairline stub at zero
      svg.append(
        svgEl('rect', {
          x: num(x),
          y: String(baseY - 2),
          width: num(slotW),
          height: '2',
          rx: '1',
          class: 'insights-bar insights-bar--stub',
        }),
      );
    }
    const axis = svgEl('text', {
      x: num(cx),
      y: String(H - 6),
      'text-anchor': 'middle',
      class: 'insights-axis',
    });
    axis.textContent = WEEKDAYS[d.date.getDay()] ?? '';
    svg.append(axis);
  });

  return svg;
}

/* ---- the history-derived sections ----------------------------------------- */

function chartSection(entries: HistoryEntry[], isDemo: boolean): HTMLElement {
  const sec = c.section('Last 7 days', 'Words per day over the last week.');
  const box = document.createElement('div');
  box.className = 'insights-chart';
  box.append(buildChartSvg(last7Days(entries)));
  const caption = document.createElement('p');
  caption.className = 'insights-chart__caption';
  caption.textContent = isDemo
    ? 'Words dictated per day — from local history (demo data in the browser).'
    : 'Words dictated per day — from local history.';
  box.append(caption);
  sec.append(box);
  return sec;
}

function emptyLine(text: string): HTMLElement {
  const p = document.createElement('p');
  p.className = 'insights-empty muted';
  p.textContent = text;
  return p;
}

function byAppSection(entries: HistoryEntry[]): HTMLElement {
  const sec = c.section('By app', 'Total words per focused app.');
  if (entries.length === 0) {
    sec.append(emptyLine('No dictations recorded yet.'));
    return sec;
  }
  const totals = appTotals(entries);
  const max = totals[0]?.words ?? 0; // sorted desc — the widest share bar
  const list = document.createElement('div');
  list.className = 'insights-apps';
  for (const t of totals) {
    const row = document.createElement('div');
    row.className = 'insights-app';
    const headEl = document.createElement('div');
    headEl.className = 'insights-app__head';
    const name = document.createElement('span');
    name.className = 'insights-app__name';
    name.textContent = t.app;
    const words = document.createElement('span');
    words.className = 'insights-app__words';
    words.textContent = t.words.toLocaleString();
    headEl.append(name, words);
    const track = document.createElement('div');
    track.className = 'insights-app__track';
    const fill = document.createElement('div');
    fill.className = 'insights-app__fill';
    fill.style.width = max > 0 ? `${Math.round((t.words / max) * 100)}%` : '0%';
    track.append(fill);
    row.append(headEl, track);
    list.append(row);
  }
  sec.append(list);
  return sec;
}

function longestSection(entries: HistoryEntry[]): HTMLElement {
  const sec = c.section('Longest dictation', 'The longest single dictation in local history.');
  let longest: HistoryEntry | null = null;
  for (const e of entries) {
    if (longest === null || e.words > longest.words) longest = e;
  }
  if (longest === null) {
    sec.append(emptyLine('No dictations recorded yet.'));
    return sec;
  }
  const box = document.createElement('div');
  box.className = 'insights-longest';
  const text = document.createElement('p');
  text.className = 'insights-longest__text';
  text.textContent = longest.text; // one-line ellipsis via css
  const meta = document.createElement('p');
  meta.className = 'insights-longest__meta';
  const words = document.createElement('span');
  words.className = 'insights-mono';
  words.textContent = longest.words.toLocaleString();
  meta.append(words, ` words · ${longest.app}`);
  box.append(text, meta);
  sec.append(box);
  return sec;
}

/* ---- render ---------------------------------------------------------------- */

function render(root: HTMLElement): void {
  // Drop the previous render's subscriptions before wiring new ones.
  if (unsubStats !== null) {
    unsubStats();
    unsubStats = null;
  }
  if (cancelStatsWait !== null) {
    cancelStatsWait();
    cancelStatsWait = null;
  }

  const isDemo = store.hostKind === 'mock';

  root.append(
    reveal(c.section('Insights', 'Your dictation activity, from local history.'), 0),
  );

  /* ---- Today: three hairline rows from the one-shot stats event --------- */

  const today = reveal(c.section('Today', 'Dictation counters so far today.'), 1);
  const todayHost = document.createElement('div');
  todayHost.setAttribute('data-skeleton-template', 'rows');

  const valDictations = statValue();
  const valWords = statValue();
  const valCorrections = statValue();
  const statsRows = [
    c.row('Dictations', valDictations),
    c.row('Words', valWords),
    c.row('Corrections', valCorrections),
  ];
  const paintStats = (st: DayStats): void => {
    valDictations.textContent = st.dictations.toLocaleString();
    valWords.textContent = st.words.toLocaleString();
    valCorrections.textContent = st.corrections.toLocaleString();
  };

  skeletonHandoff(todayHost, (): Promise<void> =>
    new Promise<void>((resolve) => {
      let done = false;
      let timer = 0;
      const finish = (): void => {
        if (done) return;
        done = true;
        if (timer !== 0) window.clearTimeout(timer);
        if (cancelStatsWait === cancel) cancelStatsWait = null;
        todayHost.append(...statsRows);
        resolve();
      };
      const cancel = (): void => finish(); // re-render while waiting
      cancelStatsWait = cancel;
      // ONE subscription per render: it fills the first stats event and
      // keeps updating the counters whenever the host pushes again.
      unsubStats = hostEvents(store.host, (e) => {
        if (e.type !== 'stats') return;
        paintStats(e.today);
        finish();
      });
      timer = window.setTimeout(() => finish(), 600); // zeros if the host stays quiet
    }),
  );
  today.append(todayHost);
  root.append(today);

  /* ---- History-derived sections behind one handoff ---------------------- */

  const historyWrap = document.createElement('div');
  historyWrap.setAttribute('data-skeleton-template', 'detail');
  skeletonHandoff(historyWrap, async (): Promise<void> => {
    const entries = await store.host.getHistory(50);
    historyWrap.append(
      reveal(chartSection(entries, isDemo), 2),
      reveal(byAppSection(entries), 3),
      reveal(longestSection(entries), 3),
    );
    // Late content: attach the interactions (reveal sweep, magnets) here —
    // the router's initAll pass already ran before this content existed.
    initAll(historyWrap);
  });
  root.append(historyWrap);
}

export function register(): void {
  registerPage({ id: 'insights', title: 'Insights', nav: true, render });
}
