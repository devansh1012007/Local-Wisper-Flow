/** Hash router: #/<pageId>. Pages register before first route. */

export interface Page {
  id: string;
  title: string;
  /** render into a fresh page root; called on every visit */
  render: (root: HTMLElement) => Promise<void> | void;
  /** shown in the top strip */
  nav?: boolean;
}

const pages: Page[] = [];
let currentId: string | null = null;
let navEl: HTMLElement | null = null;
let listeners: Array<() => void> = [];

export function registerPage(page: Page): void {
  if (pages.some((p) => p.id === page.id)) {
    throw new Error(`page already registered: ${page.id}`);
  }
  pages.push(page);
}

/** W4-D6: getPages() had zero callers and was deleted. currentPageId() is
 *  consumed by the shell (the compact "More" proxy state); navigate() is the
 *  shell's single hash path (brand, tabs, More menu). */
export function currentPageId(): string | null {
  return currentId;
}

/** Set the element that receives [data-tab] elements for active-state sync. */
export function bindNav(el: HTMLElement): void {
  navEl = el;
  syncNav();
}

export function onRouteChange(cb: () => void): void {
  listeners.push(cb);
}

/** Toggle .is-active on the bound strip's [data-tab] controls. The shell's
 *  "More" proxy (data-tab="more") is skipped — its accent state is owned by
 *  shell.ts's syncTabState, and clearing it mid-route would leave the pill
 *  dark through the async page render (the pill module re-places on a rAF
 *  and must not observe a strip with no active tab). Exported for shell.ts's
 *  responsive tabnav rebuilds (W4-D6). */
export function syncNav(): void {
  if (!navEl) return;
  navEl.querySelectorAll('[data-tab]').forEach((tab) => {
    const id = tab.getAttribute('data-tab');
    if (id === 'more') return; // the overflow proxy, not a page
    tab.classList.toggle('is-active', id === currentId);
  });
}

export function navigate(id: string): void {
  if (location.hash !== `#/${id}`) {
    location.hash = `#/${id}`;
  } else {
    void route();
  }
}

export async function route(): Promise<void> {
  const id = (location.hash || '#/home').replace(/^#\//, '') || 'home';
  const page = pages.find((p) => p.id === id) ?? pages.find((p) => p.id === 'home');
  if (!page) return;
  currentId = page.id;
  document.title = `${page.title} — Local WisperFlow`;
  syncNav();
  const root = document.querySelector<HTMLElement>('#page-root');
  if (root) {
    root.replaceChildren();
    await page.render(root);
    // micro-interactions re-attach after every render (CONVENTIONS.md)
    const { initAll } = await import('./interactions/index.js');
    initAll(root);
    root.scrollTop = 0;
  }
  for (const cb of listeners) cb();
}

export function startRouter(): void {
  window.addEventListener('hashchange', () => void route());
  void route();
}
