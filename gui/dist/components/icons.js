/** Inline icon set — stroke-based, viewBox 0 0 20 20, currentColor, fill none,
 *  stroke-width 1.5, round caps/joins, rendered at 20×20 by default (CSS can
 *  resize any instance via `svg { width/height }`). Geometric, consistent,
 *  Lucide-style but original paths. Icons render with `currentColor` so they
 *  inherit text color everywhere.
 *
 *  `icon(id)` returns markup for innerHTML injection (skeleton handoff,
 *  crossfade layers); `iconEl(id)` returns a parsed SVGSVGElement to append.
 *  Unknown ids render a small circle glyph — icons never throw. */
const SVG_NS = 'http://www.w3.org/2000/svg';
/** Inner markup per icon id. Each entry is one or more <path>/<circle>/
 *  <rect> elements using the shared stroke attributes set on the root <svg>. */
const GLYPHS = {
    // microphone: capsule + cradle arc + stem + base
    mic: [
        '<path d="M7 10V5a3 3 0 0 1 6 0v5a3 3 0 0 1-6 0z"/>',
        '<path d="M4.5 9.5v.5a5.5 5.5 0 0 0 11 0v-.5"/>',
        '<path d="M10 15.5v2M7.5 17.5h5"/>',
    ],
    // microphone muted: capsule + slash
    'mic-off': [
        '<path d="M7 10V5a3 3 0 0 1 6 0v5a3 3 0 0 1-6 0z"/>',
        '<path d="M4 4l12 12"/>',
    ],
    check: ['<path d="M4 10.5l4 4L16 5.5"/>'],
    x: ['<path d="M5 5l10 10M15 5L5 15"/>'],
    'chevron-down': ['<path d="M5 8l5 5 5-5"/>'],
    'chevron-right': ['<path d="M8 5l5 5-5 5"/>'],
    // gear: ring + eight radial teeth at 45° steps
    settings: [
        '<circle cx="10" cy="10" r="4"/>',
        '<path d="M14.9 10h2.2M10 14.9v2.2M5.1 10H2.9M10 5.1V2.9"/>',
        '<path d="M13.5 13.5l1.5 1.5M6.5 13.5L5 15M6.5 6.5L5 5M13.5 6.5L15 5"/>',
    ],
    // cloud: long left bulge + right cap, closed along the baseline
    cloud: ['<path d="M14.5 15.5H8a5.5 5.5 0 1 1 5.3-7h1.2a3.5 3.5 0 1 1 0 7z"/>'],
    // broom: diagonal handle + perpendicular band + three parallel bristles
    broom: [
        '<path d="M17 3l-6.5 6.5"/>',
        '<path d="M7 6l7 7"/>',
        '<path d="M7.5 6.5L3 11M10 9l-4.5 4.5M12.5 11.5L8 16"/>',
    ],
    // history: clock (hands) wrapped by a counter-clockwise arrow
    history: [
        '<path d="M2.5 10a7.5 7.5 0 1 0 7.5-7.5 8.1 8.1 0 0 0-5.6 2.3L2.5 6.7"/>',
        '<path d="M2.5 2.5v4.2h4.2"/>',
        '<path d="M10 10V6.6M10 10l2.7 1.7"/>',
    ],
    // book: cover with rounded spine + page edge
    book: ['<path d="M4 4.5A2 2 0 0 1 6 3h11v14H6a2 2 0 0 1-2-2z"/>', '<path d="M6 3v14"/>'],
    // scissors: two handle rings + crossing blades
    scissors: [
        '<circle cx="5" cy="5" r="2.2"/>',
        '<circle cx="5" cy="15" r="2.2"/>',
        '<path d="M6.8 6.4L16.5 15.5M6.8 13.6L16.5 4.5"/>',
    ],
    // users: head + shoulders, plus a second smaller figure behind
    users: [
        '<circle cx="7.5" cy="6" r="3.2"/>',
        '<path d="M2.2 17a5.3 5.3 0 0 1 10.6 0"/>',
        '<circle cx="15.2" cy="7.2" r="2.5"/>',
        '<path d="M17 17a4.4 4.4 0 0 0-4.4-4.4"/>',
    ],
    // chart: baseline + three ascending bars
    chart: ['<path d="M3 16.5h14"/>', '<path d="M6 16.5V11.5M10 16.5V9M14 16.5V6.5"/>'],
    shield: ['<path d="M10 2.5l6.5 2.5v5c0 3.8-2.7 6.5-6.5 7.5-3.8-1-6.5-3.7-6.5-7.5V5z"/>'],
    info: [
        '<circle cx="10" cy="10" r="7.5"/>',
        '<path d="M10 9.2v4.3"/>',
        '<path d="M10 6.1v.1"/>',
    ],
    // keyboard: keybed outline + key dots + spacebar
    keyboard: [
        '<rect x="2.5" y="5.75" width="15" height="8.5" rx="1.5"/>',
        '<path d="M5 8.8h.01M7.5 8.8h.01M10 8.8h.01M12.5 8.8h.01M15 8.8h.01"/>',
        '<path d="M7 11.4h6"/>',
    ],
    volume: [
        '<path d="M4 7.5h2.5L10 4v12l-3.5-3.5H4z"/>',
        '<path d="M12.5 7.5a3.5 3.5 0 0 1 0 5"/>',
        '<path d="M14.8 5.2a6.3 6.3 0 0 1 0 9.6"/>',
    ],
    'volume-off': [
        '<path d="M4 7.5h2.5L10 4v12l-3.5-3.5H4z"/>',
        '<path d="M13 8.5l4 4M17 8.5l-4 4"/>',
    ],
    search: ['<circle cx="9" cy="9" r="5.5"/>', '<path d="M13 13l4.5 4.5"/>'],
    plus: ['<path d="M10 4.5v11M4.5 10h11"/>'],
    // trash: lid + handle + tapered body + two tines
    trash: [
        '<path d="M4 5.5h12"/>',
        '<path d="M8 5.5V4a1 1 0 0 1 1-1h2a1 1 0 0 1 1 1v1.5"/>',
        '<path d="M5.5 5.5l.8 10a2 2 0 0 0 2 1.9h4.4a2 2 0 0 0 2-1.9l.8-10"/>',
        '<path d="M8.5 8.5v5M11.5 8.5v5"/>',
    ],
    // pencil: body with flat tip + ferrule cut
    edit: ['<path d="M4 13l9.5-9.5 3 3L7 16H4z"/>', '<path d="M12 5l3 3"/>'],
    // alert: triangle + bar + dot
    alert: ['<path d="M10 3.5L18 16.5H2z"/>', '<path d="M10 8.5V12"/>', '<path d="M10 14.8v.1"/>'],
};
/** Fallback glyph for unknown ids — a small circle. Never throws. */
const UNKNOWN_GLYPH = ['<circle cx="10" cy="10" r="4.5"/>'];
/** Inline SVG markup for `id`, ready for innerHTML injection. */
export function icon(id) {
    const parts = GLYPHS[id] ?? UNKNOWN_GLYPH;
    return (`<svg xmlns="${SVG_NS}" viewBox="0 0 20 20" width="20" height="20" fill="none" ` +
        'stroke="currentColor" stroke-width="1.5" stroke-linecap="round" ' +
        `stroke-linejoin="round" aria-hidden="true" focusable="false">${parts.join('')}</svg>`);
}
/** Parsed SVGSVGElement for `id`, ready to append. */
export function iconEl(id) {
    const host = document.createElement('div');
    host.innerHTML = icon(id);
    const first = host.firstElementChild;
    if (first instanceof SVGSVGElement)
        return first;
    // Unreachable by construction (icon() always wraps its glyph in a root
    // <svg>); the guard keeps the signature total without non-null assertions.
    return document.createElementNS(SVG_NS, 'svg');
}
