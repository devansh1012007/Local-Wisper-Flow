UP-SC1 evidence - CI supply-chain pins (2026-12-20)
==================================================

SUMMARY
-------
The repo's supply-chain rule (stated in release.yml's header and in main's
ci.yml header: "every `uses:` is pinned to a commit SHA... Bump = replace
the SHA and the version comment together, in BOTH workflows") was violated
by the branch's rewritten .github/workflows/ci.yml, which carried 5 floating
@vN tags (3x actions/checkout@v4, actions/cache@v4, actions/upload-
artifact@v4), while the two open dependabot PRs (#11: actions/cache
v4.3.0 -> v6.1.0, #12: actions/checkout v4.4.0 -> v7.0.1) proposed bumps
that were never applied. This change pins all 5 floating ci.yml uses to
commit SHAs (checkout to the dependabot-#12 v7.0.1 SHA, cache to the
dependabot-#11 v6.1.0 SHA, upload-artifact same-major to v4.6.2), applies
the same two dependabot bumps to release.yml (SHA + version comment
replaced together per the rule), restores the supply-chain rule header
comment in ci.yml (lost in the branch rewrite; modeled on release.yml's),
and corrects the stale P1-7 ledger row in docs/PROGRESS.md (ONNX pin
actually RESOLVED 2026-12-19 per QUESTIONS #10) plus appends the UP-SC1
row documenting this work.

VERIFICATION (run from the worktree root, 2026-12-20)
-----------------------------------------------------
$ python3 -c "import yaml,sys; yaml.safe_load(open('.github/workflows/ci.yml')); yaml.safe_load(open('.github/workflows/release.yml')); print('YAML OK')"
YAML OK

$ grep -n "uses:" .github/workflows/*.yml
.github/workflows/ci.yml:8:# Supply-chain rule: every `uses:` is pinned to a commit SHA - a moved tag
.github/workflows/ci.yml:21:      - uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1
.github/workflows/ci.yml:148:      - uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1
.github/workflows/ci.yml:278:      - uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1
.github/workflows/ci.yml:281:        uses: actions/cache@55cc8345863c7cc4c66a329aec7e433d2d1c52a9 # v6.1.0
.github/workflows/ci.yml:304:        uses: actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02 # v4.6.2
.github/workflows/release.yml:19:# Supply-chain rule: every `uses:` is pinned to a commit SHA - this job
.github/workflows/release.yml:36:      - uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1
.github/workflows/release.yml:39:        uses: actions/cache@55cc8345863c7cc4c66a329aec7e433d2d1c52a9 # v6.1.0

(The ci.yml:8 and release.yml:19 matches are the rule header comments
themselves, not workflow steps.) Every actual uses: line above is a 40-hex
commit SHA followed by a "# vX.Y.Z" version comment; no @vN floating tags
remain in either workflow (verified additionally with
grep -nE "uses:.*@v[0-9]" .github/workflows/*.yml -> no matches, exit 1).
Remote CI run of these workflows is pending (not pushed from this session;
the orchestrator handles push).

EXACT LINE REPLACEMENTS MADE
----------------------------
.github/workflows/ci.yml:
  line ~21  (was ~17,  pre-header-insert): - uses: actions/checkout@v4
      ->  - uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1
  line ~148 (was ~144):                     - uses: actions/checkout@v4
      ->  - uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1
  line ~278 (was ~274):                     - uses: actions/checkout@v4
      ->  - uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1
  line ~281 (was ~277):                     uses: actions/cache@v4
      ->  uses: actions/cache@55cc8345863c7cc4c66a329aec7e433d2d1c52a9 # v6.1.0
  line ~304 (was ~300):                     uses: actions/upload-artifact@v4
      ->  uses: actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02 # v4.6.2
  header (after the Linux-port note block, lines 7-10): added the missing
  supply-chain rule comment, modeled on release.yml's note:
  "# Supply-chain rule: every `uses:` is pinned to a commit SHA - a moved tag
   # under `actions/*` must never silently change what CI runs. Bump = replace
   # the SHA and the version comment together, in BOTH workflows."

.github/workflows/release.yml:
  line 36: - uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0
      ->  - uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1
  line 39: uses: actions/cache@0057852bfaa89a56745cba8c7296529d2fc39830 # v4.3.0
      ->  uses: actions/cache@55cc8345863c7cc4c66a329aec7e433d2d1c52a9 # v6.1.0

docs/PROGRESS.md:
  P1-7 row: status "DONE (ONNX pin pending owner)" -> "DONE"; notes ONNX
  sentence now points at the resolution: "RESOLVED 2026-12-19 per QUESTIONS
  #10: ONNXRUNTIME_SHA256 pinned in scripts/install_ubuntu_deps.sh to
  v1.20.1 (67db4dc1...a105), download+verify+extract green" (rest of the row
  kept).
  New UP-SC1 row appended at the end of the table documenting this change.

DEPENDABOT PRS #11 / #12
------------------------
Dependabot PR #11 (actions/cache v4.3.0 -> v6.1.0) and PR #12
(actions/checkout v4.4.0 -> v7.0.1) are SUPERSEDED by this change: their
exact target SHAs are now applied in BOTH workflows. They will be closed as
superseded once the port PR #10 lands on main - NOT closed by this session
(another agent handles the PR housekeeping).
