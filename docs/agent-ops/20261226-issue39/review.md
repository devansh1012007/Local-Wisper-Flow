# Issue #39 fix — final wave review record (2026-12-26)

Coder -> senior reviewer APPROVE AFTER P1s -> both P1s were documentation-shaped and are
applied (f578ce8): the guarded-close site count corrected to the eight handle-using call
sites, and the #38 merge recipe recorded in docs/STT_CLOUD.md. The CancelGuard state
machine verified correct (one-closer CAS, claim-publish-close ordering, post-join freeze);
200-round threaded stress + TSan clean.

Gate evidence: light-gates.txt (ALL GREEN), tsan.txt (le-tsan GREEN, 0 race reports).
Suite at HEAD: 816 cases / 15,500 assertions (baseline 808/15,059).
G3: all 7 Windows TUs clean.
