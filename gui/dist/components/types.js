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
export {};
