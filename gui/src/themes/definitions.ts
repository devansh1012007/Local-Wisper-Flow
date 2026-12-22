/** The 20 themes (W1-A1). Pure data — no logic, one type-only import.
 *
 *  Every theme supplies the SAME token structure (CONVENTIONS.md rule 2:
 *  themes differ by COLOR only; layout/spacing/radii/motion are shared).
 *  Contrast is law (rule 3): every palette here passes
 *  `themes/validate.ts` — see `npm run themes:check`.
 *
 *  Provenance: each `origin` records whether the identity hexes are the
 *  product owner's exact palette or derived, plus EVERY nudge made to satisfy
 *  a contrast rule (given hue kept, lightness only adjusted).
 *
 *  Derived-token recipe (documented here, applied by hand):
 *   - surface: one step up from bg (dark: lighter / light: brighter white)
 *   - surfaceAlt: two steps up (light themes: warm hover tint — nothing is
 *     brighter than the white surface)
 *   - hairline: subtle rule color near the surface step
 *   - accentHover: one lightness step along the accent hue (direction chosen
 *     so the >= 3:1 pairs AND onAccent >= 4.5:1 on the hover fill pass — on
 *     dark-ink themes that means LIGHTER, W6-D2: the 5 originally darker
 *     hovers failed the newly gated onAccent/accentHover pair)
 *   - accentSoft: the accent at 12% alpha (selection wash, chips; thinned
 *     to 7-8% on the three themes where the ghost-hover >= 3:1 pair needed
 *     it, W6-D2)
 *   - border: muted blended toward the binding page level until the worst of
 *     border/bg, border/surface lands ~3.25-3.5:1 (perceived control boundary)
 *   - onErr: theme ink on dark themes / white on light themes against errFill;
 *     five dark errFills were lightened one step toward their err text so the
 *     ink pair clears 4.5:1 with margin (W4-D3, see each theme's origin)
 *   - scrim: black at 0.55 (dark) / 0.35 (light)
 *   - shadowStrength: 0.30-0.50 dark / 0.12-0.20 light
 */

import type { ThemeDefinition } from './types.js';

export const THEMES: ThemeDefinition[] = [
  // ======================= theme-factory ten =======================
  {
    id: 'ocean-depths',
    name: 'Ocean Depths',
    appearance: 'dark',
    blurb: 'Professional maritime calm — deep navy, teal accents, seafoam secondaries.',
    origin:
      'theme-factory: exact palette (bg #1a2332, accent #2d8b8b, muted #a8dadc, ' +
      'text #f1faee as given); surface stack + status colors derived; ' +
      'onAccent derived dark (white fails 4.5:1 on #2d8b8b)',
    tokens: {
      bg: '#1a2332',
      surface: '#212d40',
      surfaceAlt: '#28374e',
      hairline: '#334563',
      border: '#62808b',
      text: '#f1faee',
      muted: '#a8dadc',
      accent: '#2d8b8b',
      accentHover: '#3aa0a0',
      accentSoft: 'rgba(45, 139, 139, 0.12)',
      onAccent: '#081019',
      ok: '#7fd4b0',
      warn: '#e8c46a',
      err: '#f2a2a6',
      errFill: '#d16a72',
      onErr: '#081019',
      scrim: 'rgba(0, 0, 0, 0.55)',
      shadowStrength: 0.42,
    },
  },
  {
    id: 'sunset-boulevard',
    name: 'Sunset Boulevard',
    appearance: 'light',
    blurb: 'Warm golden-hour energy — burnt orange over warm sand, deep purple ink.',
    fontDisplay: 'Georgia, "DejaVu Serif", "Times New Roman", serif',
    origin:
      'theme-factory: accent darkened from given #e76f51 to #d96042 (3:1 on bg + ' +
      '4.5:1 onAccent); hover first deepened to #c85539, then re-lightened to ' +
      '#ce684f (W6-D2) so the on-accent ink clears 4.5:1 on the hover fill; ' +
      'accentSoft thinned from 12% to 7% (W6-D2) so accent text on the wash ' +
      'clears 3:1 (ghost hover); bg derived from the warm-sand family (#e9c46a); ' +
      'warn derived from the sand family, muted from the ink family',
    tokens: {
      bg: '#faf3e7',
      surface: '#ffffff',
      surfaceAlt: '#f6ecdc',
      hairline: '#e7d9c2',
      border: '#7c868b',
      text: '#264653',
      muted: '#5c6b74',
      accent: '#d96042',
      accentHover: '#ce684f',
      accentSoft: 'rgba(217, 96, 66, 0.07)',
      onAccent: '#1c130d',
      ok: '#2e6b3f',
      warn: '#8a5d10',
      err: '#a8281f',
      errFill: '#a8281f',
      onErr: '#ffffff',
      scrim: 'rgba(0, 0, 0, 0.35)',
      shadowStrength: 0.15,
    },
  },
  {
    id: 'forest-canopy',
    name: 'Forest Canopy',
    appearance: 'dark',
    blurb: 'Natural and grounded earth tones — canopy greens on forest-floor shade.',
    origin:
      'theme-factory: exact palette (bg #12211a, text #e9f2ec, accent #58a06e, ' +
      'muted #a8c0af as given); surface stack + status colors derived; ' +
      'errFill lightened #c05a52 -> #c7645c (W4-D3) so ink onErr clears 4.5:1',
    tokens: {
      bg: '#12211a',
      surface: '#1a2c22',
      surfaceAlt: '#21382c',
      hairline: '#2f4a3a',
      border: '#677c6e',
      text: '#e9f2ec',
      muted: '#a8c0af',
      accent: '#58a06e',
      accentHover: '#6ab37f',
      accentSoft: 'rgba(88, 160, 110, 0.12)',
      onAccent: '#0c1710',
      ok: '#7fc98f',
      warn: '#dfc06c',
      err: '#ef9a96',
      errFill: '#c7645c',
      onErr: '#0c1710',
      scrim: 'rgba(0, 0, 0, 0.55)',
      shadowStrength: 0.38,
    },
  },
  {
    id: 'modern-minimalist',
    name: 'Modern Minimalist',
    appearance: 'light',
    blurb: 'Clean contemporary grayscale — charcoal ink on pure white.',
    origin:
      'theme-factory: muted darkened from given #708090 to #64737d (4.5:1 on white); ' +
      'bg/surface both #ffffff per spec — flat white, surfaceAlt is the faint hover gray',
    tokens: {
      bg: '#ffffff',
      surface: '#ffffff',
      surfaceAlt: '#f5f6f7',
      hairline: '#d3d3d3',
      border: '#838f97',
      text: '#36454f',
      muted: '#64737d',
      accent: '#36454f',
      accentHover: '#46555f',
      accentSoft: 'rgba(54, 69, 79, 0.12)',
      onAccent: '#ffffff',
      ok: '#2f6b45',
      warn: '#7a5500',
      err: '#a61e28',
      errFill: '#a61e28',
      onErr: '#ffffff',
      scrim: 'rgba(0, 0, 0, 0.35)',
      shadowStrength: 0.12,
    },
  },
  {
    id: 'golden-hour',
    name: 'Golden Hour',
    appearance: 'light',
    blurb: 'Rich warm autumnal — honeyed gold on cream linen.',
    origin:
      'theme-factory: accent darkened from given #c08a2d to #976719 (3:1 on bg + ' +
      '4.5:1 onAccent with white ink); muted darkened from given #8a7a5c to #6f6148 ' +
      '(4.5:1 on bg); hover deepened along the same gold',
    tokens: {
      bg: '#fbf5e8',
      surface: '#ffffff',
      surfaceAlt: '#f6eeda',
      hairline: '#e8dcbf',
      border: '#91856e',
      text: '#3a2f1d',
      muted: '#6f6148',
      accent: '#976719',
      accentHover: '#855a13',
      accentSoft: 'rgba(151, 103, 25, 0.12)',
      onAccent: '#ffffff',
      ok: '#3e6b2f',
      warn: '#7a5410',
      err: '#a32620',
      errFill: '#a32620',
      onErr: '#ffffff',
      scrim: 'rgba(0, 0, 0, 0.35)',
      shadowStrength: 0.16,
    },
  },
  {
    id: 'arctic-frost',
    name: 'Arctic Frost',
    appearance: 'light',
    blurb: 'Cool crisp winter — glacial blue on fresh snow.',
    origin:
      'theme-factory: muted darkened from given #6b7c8c to #5a6b7b (4.5:1 on bg); ' +
      'accent #3f8fc4 kept exact; onAccent derived dark (white fails 4.5:1 on it); ' +
      'hover lightened #3581b5 -> #4291c8 (W6-D2) so the on-accent ink clears ' +
      '4.5:1 on the hover fill; accentSoft thinned from 12% to 7% (W6-D2) so ' +
      'accent text on the wash clears 3:1 (ghost hover)',
    tokens: {
      bg: '#f3f8fc',
      surface: '#ffffff',
      surfaceAlt: '#eef4f9',
      hairline: '#d8e2ea',
      border: '#7c8a97',
      text: '#22303e',
      muted: '#5a6b7b',
      accent: '#3f8fc4',
      accentHover: '#4291c8',
      accentSoft: 'rgba(63, 143, 196, 0.07)',
      onAccent: '#0e1c28',
      ok: '#2f6b45',
      warn: '#7a5500',
      err: '#a61e28',
      errFill: '#a61e28',
      onErr: '#ffffff',
      scrim: 'rgba(0, 0, 0, 0.35)',
      shadowStrength: 0.14,
    },
  },
  {
    id: 'desert-rose',
    name: 'Desert Rose',
    appearance: 'light',
    blurb: 'Soft sophisticated dusty — rose clay over warm sand.',
    origin:
      'theme-factory: muted darkened from given #8c737a to #756066 (4.5:1 on bg); ' +
      'accent #b76e79 kept exact; onAccent derived dark (white fails 4.5:1 on it); ' +
      'hover lightened #a25c67 -> #b17680 (W6-D2) so the on-accent ink clears ' +
      '4.5:1 on the hover fill; accentSoft thinned from 12% to 8% (W6-D2) so ' +
      'accent text on the wash clears 3:1 (ghost hover)',
    tokens: {
      bg: '#f8efe9',
      surface: '#ffffff',
      surfaceAlt: '#f4e9e4',
      hairline: '#e3d3cc',
      border: '#927f83',
      text: '#4a3238',
      muted: '#756066',
      accent: '#b76e79',
      accentHover: '#b17680',
      accentSoft: 'rgba(183, 110, 121, 0.08)',
      onAccent: '#1f1116',
      ok: '#3d6b46',
      warn: '#7d5a12',
      err: '#a32636',
      errFill: '#a32636',
      onErr: '#ffffff',
      scrim: 'rgba(0, 0, 0, 0.35)',
      shadowStrength: 0.14,
    },
  },
  {
    id: 'tech-innovation',
    name: 'Tech Innovation',
    appearance: 'dark',
    blurb: 'Bold modern tech — electric blue signal on near-black.',
    origin:
      'theme-factory: exact palette (bg #0b0f14, text #e6edf3, accent #3b82f6, ' +
      'muted #8b98a8 as given); surfaceAlt carries a faint electric-blue tint; ' +
      'onAccent derived dark (white fails 4.5:1 on #3b82f6)',
    tokens: {
      bg: '#0b0f14',
      surface: '#121821',
      surfaceAlt: '#1a2434',
      hairline: '#26344a',
      border: '#626c7a',
      text: '#e6edf3',
      muted: '#8b98a8',
      accent: '#3b82f6',
      accentHover: '#5b9bf8',
      accentSoft: 'rgba(59, 130, 246, 0.12)',
      onAccent: '#0b1220',
      ok: '#6fdc95',
      warn: '#dcae4e',
      err: '#f28b8b',
      errFill: '#cc5a5a',
      onErr: '#0b1220',
      scrim: 'rgba(0, 0, 0, 0.55)',
      shadowStrength: 0.45,
    },
  },
  {
    id: 'botanical-garden',
    name: 'Botanical Garden',
    appearance: 'light',
    blurb: 'Fresh organic — sunlit foliage on paper white.',
    origin:
      'theme-factory: muted darkened from given #7a9081 to #5d7364 (4.5:1 on bg); ' +
      'accent #3e8e5a kept exact; onAccent derived dark (white fails 4.5:1 on it); ' +
      'hover lightened #327a4b -> #3e985d (W6-D2) so the on-accent ink clears ' +
      '4.5:1 on the hover fill',
    tokens: {
      bg: '#f4f9f2',
      surface: '#ffffff',
      surfaceAlt: '#ecf3ea',
      hairline: '#d7e2d5',
      border: '#7b8e80',
      text: '#243529',
      muted: '#5d7364',
      accent: '#3e8e5a',
      accentHover: '#3e985d',
      accentSoft: 'rgba(62, 142, 90, 0.12)',
      onAccent: '#08140d',
      ok: '#2e6b3f',
      warn: '#7a5c12',
      err: '#a32630',
      errFill: '#a32630',
      onErr: '#ffffff',
      scrim: 'rgba(0, 0, 0, 0.35)',
      shadowStrength: 0.15,
    },
  },
  {
    id: 'midnight-galaxy',
    name: 'Midnight Galaxy',
    appearance: 'dark',
    blurb: 'Dramatic cosmic tones — deep purple night, lavender light.',
    fontBody: '"FreeSans", "Segoe UI", system-ui, sans-serif',
    fontDisplay: '"FreeSans", "Segoe UI Semibold", system-ui, sans-serif',
    origin:
      'theme-factory: exact palette; errFill lightened #c65a70 -> #cc6477 ' +
      '(W4-D3) so ink onErr clears 4.5:1 with margin',
    tokens: {
      bg: '#2b1e3e',
      surface: '#342548',
      surfaceAlt: '#3d2f55',
      hairline: '#4a4e8f',
      border: '#7f769a',
      text: '#e6e6fa',
      muted: '#a9a4c8',
      accent: '#a490c2',
      accentHover: '#b6a4d1',
      accentSoft: 'rgba(164, 144, 194, 0.12)',
      onAccent: '#17102a',
      ok: '#8fd1a0',
      warn: '#e0b35a',
      err: '#f09a9e',
      errFill: '#cc6477',
      onErr: '#17102a',
      scrim: 'rgba(0, 0, 0, 0.55)',
      shadowStrength: 0.4,
    },
  },

  // ========================= original ten =========================
  {
    id: 'slate-noir',
    name: 'Slate Noir',
    appearance: 'dark',
    blurb: 'Graphite surfaces with a lime signal — the signed-off default.',
    origin:
      'Hairline Graphite + lime signal (signed-off 2026-11-09); errFill ' +
      'lightened #c65a61 -> #ca5f66 (W4-D3) so ink onErr clears 4.5:1 with margin',
    tokens: {
      // EXACTLY gui/styles/tokens.css :root — this is the registry fallback.
      bg: '#101214',
      surface: '#17191c',
      surfaceAlt: '#1d2023',
      hairline: '#2a2d31',
      border: '#686b6e',
      text: '#e8e9ea',
      muted: '#9a9da1',
      accent: '#b8e04a',
      accentHover: '#c9ef5f',
      accentSoft: 'rgba(184, 224, 74, 0.12)',
      onAccent: '#101214',
      ok: '#8fd1a0',
      warn: '#e0b35a',
      err: '#f08a8f',
      errFill: '#ca5f66',
      onErr: '#101214',
      scrim: 'rgba(0, 0, 0, 0.55)',
      shadowStrength: 0.35,
    },
  },
  {
    id: 'paper-white',
    name: 'Paper White',
    appearance: 'light',
    blurb: 'Hairline paper — warm white, ink text, quiet lime signal.',
    origin:
      'Hairline Paper (signed-off palette); accent darkened #5c7a1e -> #4c6619 ' +
      '(W4-D3): ghost hover puts accent text on the accent-soft wash, and the ' +
      'old lime only reached 3.96:1 there — the darker signal now clears 4.5:1 ' +
      'on the wash while white onAccent and accent/bg gain margin; hover and ' +
      'accentSoft re-derived along the same lime',
    tokens: {
      bg: '#f7f7f5',
      surface: '#ffffff',
      surfaceAlt: '#f0f0ed',
      hairline: '#e2e2df',
      border: '#878783',
      text: '#1a1a18',
      muted: '#6b6b66',
      accent: '#4c6619',
      accentHover: '#5a7520',
      accentSoft: 'rgba(76, 102, 25, 0.12)',
      onAccent: '#ffffff',
      ok: '#2f6b45',
      warn: '#7a5500',
      err: '#a61e28',
      errFill: '#a61e28',
      onErr: '#ffffff',
      scrim: 'rgba(0, 0, 0, 0.35)',
      shadowStrength: 0.12,
    },
  },
  {
    id: 'aurora-borealis',
    name: 'Aurora Borealis',
    appearance: 'dark',
    blurb: 'Northern lights over polar night — green shimmer on deep blue-black.',
    origin:
      'original ten; exact bg/text/accent/muted; surface stack derived (blue-tinted ' +
      'steps), onAccent = bg, status colors derived',
    tokens: {
      bg: '#0a1420',
      surface: '#10202f',
      surfaceAlt: '#16293c',
      hairline: '#1f3448',
      border: '#5f7281',
      text: '#e7f0f6',
      muted: '#93a8b8',
      accent: '#52d273',
      accentHover: '#6bde88',
      accentSoft: 'rgba(82, 210, 115, 0.12)',
      onAccent: '#0a1420',
      ok: '#7fd1a8',
      warn: '#e0bd5a',
      err: '#f09a9e',
      errFill: '#cc6068',
      onErr: '#0a1420',
      scrim: 'rgba(0, 0, 0, 0.55)',
      shadowStrength: 0.4,
    },
  },
  {
    id: 'cyber-neon',
    name: 'Cyber Neon',
    appearance: 'dark',
    blurb: 'Neon night city — hot pink signal on black-violet.',
    origin:
      'original ten; exact bg/text/accent/muted; surfaceAlt carries a faint cyan ' +
      'tint; onAccent = bg (dark ink reads on hot pink); errFill lightened ' +
      '#d63d6e -> #da4270 (W4-D3) so ink onErr clears 4.5:1 with margin',
    tokens: {
      bg: '#0a0a12',
      surface: '#12121d',
      surfaceAlt: '#171830',
      hairline: '#23243d',
      border: '#66667d',
      text: '#e8e8f4',
      muted: '#9a9ab8',
      accent: '#ff3d8e',
      accentHover: '#ff5f9f',
      accentSoft: 'rgba(255, 61, 142, 0.12)',
      onAccent: '#0a0a12',
      ok: '#4fd6a0',
      warn: '#f2c94c',
      err: '#ff6b81',
      errFill: '#da4270',
      onErr: '#0a0a12',
      scrim: 'rgba(0, 0, 0, 0.55)',
      shadowStrength: 0.46,
    },
  },
  {
    id: 'rose-quartz',
    name: 'Rose Quartz',
    appearance: 'light',
    blurb: 'Soft rosy warmth — dusty rose on blush white.',
    origin:
      'original ten; muted darkened from #8a737a to #6f5b61 (4.5:1 on bg); accent ' +
      '#c26a7a kept exact; onAccent derived dark (white fails 4.5:1 on it); ' +
      'hover lightened #ab5565 -> #ba7380 (W6-D2) so the on-accent ink clears ' +
      '4.5:1 on the hover fill',
    tokens: {
      bg: '#fbf4f3',
      surface: '#ffffff',
      surfaceAlt: '#f6e9ea',
      hairline: '#e6d4d6',
      border: '#938387',
      text: '#443438',
      muted: '#6f5b61',
      accent: '#c26a7a',
      accentHover: '#ba7380',
      accentSoft: 'rgba(194, 106, 122, 0.12)',
      onAccent: '#2b1218',
      ok: '#33684a',
      warn: '#7d5410',
      err: '#a32630',
      errFill: '#a32630',
      onErr: '#ffffff',
      scrim: 'rgba(0, 0, 0, 0.35)',
      shadowStrength: 0.15,
    },
  },
  {
    id: 'solar-flare',
    name: 'Solar Flare',
    appearance: 'dark',
    blurb: 'Ember light — molten amber on charred umber.',
    origin:
      'original ten; exact bg/text/accent/muted; surface stack derived (ember ' +
      'steps); onAccent = bg',
    tokens: {
      bg: '#1d1208',
      surface: '#271a0d',
      surfaceAlt: '#2e2214',
      hairline: '#40301d',
      border: '#796b57',
      text: '#f4ead9',
      muted: '#b5a68d',
      accent: '#f5a623',
      accentHover: '#ffb63d',
      accentSoft: 'rgba(245, 166, 35, 0.12)',
      onAccent: '#1d1208',
      ok: '#8fd19b',
      warn: '#e6c268',
      err: '#f0968f',
      errFill: '#cc5f48',
      onErr: '#1d1208',
      scrim: 'rgba(0, 0, 0, 0.55)',
      shadowStrength: 0.4,
    },
  },
  {
    id: 'tokyo-dusk',
    name: 'Tokyo Dusk',
    appearance: 'dark',
    blurb: 'Tokyo nightfall — blue-violet dusk with a soft city glow.',
    origin:
      'original ten; exact bg/text/accent/muted; surface stack derived; onAccent ' +
      'derived dark (white fails 4.5:1 on #7aa2f7)',
    tokens: {
      bg: '#16161e',
      surface: '#1d1d29',
      surfaceAlt: '#232335',
      hairline: '#2e2e45',
      border: '#6a6e8a',
      text: '#d6dcf3',
      muted: '#8b90b3',
      accent: '#7aa2f7',
      accentHover: '#8db1f9',
      accentSoft: 'rgba(122, 162, 247, 0.12)',
      onAccent: '#10101a',
      ok: '#7fd19b',
      warn: '#e0bd5a',
      err: '#f08f9e',
      errFill: '#cc5f77',
      onErr: '#10101a',
      scrim: 'rgba(0, 0, 0, 0.55)',
      shadowStrength: 0.4,
    },
  },
  {
    id: 'vapor-wave',
    name: 'Vapor Wave',
    appearance: 'dark',
    blurb: 'Retro-future sunset — hot pink on ultraviolet.',
    origin:
      'original ten; exact bg/text/accent/muted; surfaceAlt carries a faint tint of ' +
      'the secondary cyan #01cdfe; onAccent = bg',
    tokens: {
      bg: '#1a1033',
      surface: '#241845',
      surfaceAlt: '#251f4e',
      hairline: '#3b2c63',
      border: '#756994',
      text: '#f0e6ff',
      muted: '#a79ac4',
      accent: '#ff71ce',
      accentHover: '#ff85d6',
      accentSoft: 'rgba(255, 113, 206, 0.12)',
      onAccent: '#1a1033',
      ok: '#58e0c0',
      warn: '#f2c94c',
      err: '#ff8fa8',
      errFill: '#d94f8e',
      onErr: '#1a1033',
      scrim: 'rgba(0, 0, 0, 0.55)',
      shadowStrength: 0.44,
    },
  },
  {
    id: 'clay-terracotta',
    name: 'Clay Terracotta',
    appearance: 'light',
    blurb: 'Sun-baked clay — terracotta over warm chalk.',
    origin:
      'original ten; muted darkened from #82726a to #6b5c55 (4.5:1 on bg); accent ' +
      '#b0563a kept exact and clears 4.5:1 with white onAccent',
    tokens: {
      bg: '#f7f1ec',
      surface: '#ffffff',
      surfaceAlt: '#f2e8e0',
      hairline: '#e2d4c9',
      border: '#8f837c',
      text: '#3e2f28',
      muted: '#6b5c55',
      accent: '#b0563a',
      accentHover: '#9a4730',
      accentSoft: 'rgba(176, 86, 58, 0.12)',
      onAccent: '#ffffff',
      ok: '#3c6b45',
      warn: '#7d5817',
      err: '#a3261f',
      errFill: '#a3261f',
      onErr: '#ffffff',
      scrim: 'rgba(0, 0, 0, 0.35)',
      shadowStrength: 0.16,
    },
  },
  {
    id: 'deep-emerald',
    name: 'Deep Emerald',
    appearance: 'dark',
    blurb: 'Deep gemstone greens — emerald signal on forest black.',
    origin:
      'original ten; exact bg/text/accent/muted; surface stack derived; ' +
      'onAccent = bg; errFill lightened #c65a52 -> #ce675e (W4-D3) so ink ' +
      'onErr clears 4.5:1 with margin',
    tokens: {
      bg: '#0c1f17',
      surface: '#12291e',
      surfaceAlt: '#183526',
      hairline: '#264535',
      border: '#607c6e',
      text: '#e4f2ea',
      muted: '#94b3a4',
      accent: '#34d399',
      accentHover: '#4fe0a8',
      accentSoft: 'rgba(52, 211, 153, 0.12)',
      onAccent: '#0c1f17',
      ok: '#7fd1a0',
      warn: '#e0b35a',
      err: '#f09a8f',
      errFill: '#ce675e',
      onErr: '#0c1f17',
      scrim: 'rgba(0, 0, 0, 0.55)',
      shadowStrength: 0.4,
    },
  },
];
