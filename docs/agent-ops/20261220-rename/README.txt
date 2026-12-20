Rename session 2026-12-20 (branch linux/ubuntu-24.04, post-sweep tree)

1. rename-sweep verification greps (run from repo root):
   grep -rni "echo[ _-]?flow" (excl .git/build*/third_party) = 0 hits
   grep -rn "Local Wisper Flow" = 0 hits
   74 tracked files changed, 185 literal replacements
   (EchoFlowSetup 11, EchoFlow.exe 14, EchoFlow.rc 9, EchoFlow 38,
    "Echo flow" 20, "Local Wisper Flow" 93)

2. light-gates.txt   - scripts/light-gates.sh: ALL GREEN
   (G1 0 warnings, G2 lwf-tests Passed, G4, privacy, smoke banner,
    daemon headless smoke)

3. le-tsan.txt       - scripts/le-tsan.sh: GREEN, TSan race reports: 0
   (suite + daemon smoke under TSan)
