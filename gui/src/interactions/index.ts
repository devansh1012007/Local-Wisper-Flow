/** The nine micro-interactions — attach layer. initAll(root) is called by
 *  the router after every page render (router.ts) and by the gallery after
 *  render. This file is the FROZEN contract; each module is owned by an
 *  interactions agent. Do not add imports of pages/components here.
 *
 *  Conventions (CONVENTIONS.md):
 *  - attach through data attributes: data-magnetic, [role=tab]/.tab-pill,
 *    data-skeleton, data-menu, data-expand, data-icon-swap, data-rubber,
 *    data-reveal, [data-dialog] / .stage-open
 *  - re-runnable on the same root (idempotent init, WeakSet guard)
 *  - honor motionOkay() (prefers-reduced-motion)
 */

import { initMagnetic } from './magnetic.js';
import { initTabPills } from './tab-pill.js';
import { initSkeletons, skeletonHandoff } from './skeleton.js';
import { initOriginMenus } from './origin-menu.js';
import { initExpandable } from './expand.js';
import { initCrossfadeIcons, setIconState } from './crossfade-icon.js';
import { initRubberBands } from './rubber-band.js';
import { initReveals } from './reveal-mask.js';
import { initStageFocus, openDialog, closeDialog } from './stage-focus.js';
export { motionOkay, tween, spring, clamp } from './motion.js';
export { skeletonHandoff, setIconState, openDialog, closeDialog };

export function initAll(root: ParentNode = document): void {
  initMagnetic(root);
  initTabPills(root);
  initSkeletons(root);
  initOriginMenus(root);
  initExpandable(root);
  initCrossfadeIcons(root);
  initRubberBands(root);
  initReveals(root);
  initStageFocus(root);
}
