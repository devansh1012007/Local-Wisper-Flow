# Static-analysis sweep 2026-12-20 (UP-SA1)

Tool: gcc/g++ 14.2.0 (Debian) `-fanalyzer -fanalyzer-verbosity=1
-Wno-analyzer-malloc-leak` + `-Wall -Wextra -Wpedantic -Wconversion -Wshadow`
on the project's own TUs only (src/, tests/, bench/), plain toolchain for
FetchContent deps (nlohmann_json, doctest). Driver: `gxx-analyzer-wrapper.sh`
in this directory (same script ran as /tmp/lwf-sa-wrapper/g++-analyzer).
Build: light config, `build-analyzer/`, full log in `analyzer-build.txt`
(100%, all 4 targets). Pre-history: attempts 1-3 fought cc1plus OOM/ICE on
two TUs (see blocklist row below).

Totals: ~150 analyzer/warning hits on project code; **11 fixes** (2 real
defects, 9 hygiene/dead-code), **~60 sites documented false positives**,
2 TUs excluded from `-fanalyzer` (compiler-side, still strict-warning
compiled).

## Fixed

| location | message | verdict | action |
|---|---|---|---|
| src/core/SnippetStore.cpp:36 | -Wtype-limits: comparison always false | REAL BUG | `c >= 0x80` compared plain (signed) char - never true on x86; whole-word snippet matching silently broken for all non-ASCII (UTF-8) text. Fixed: `static_cast<unsigned char>(c) >= 0x80` (matching the corrected isalnum half of the same line) |
| src/core/PersonalDictionary.cpp:29 | -Wunused-function | REAL (dead + latent bug) | Dead `IsWordChar` carried a variant of the same signed-char bug (`c >= 0` - always true for ASCII, meant `>= 0x80` unsigned). Deleted; internal-linkage helper, provably unreferenced |
| src/core/AppContextResolver.cpp:120,146 | -Wmissing-field-initializers | SAFE FIX (footgun) | `AppProfile{"default"}` relied on implicit NSDMI/value-init; explicit `{"default", "", false, true, true, "ctrl+v"}` verified byte-identical to the struct defaults (casual=false, trailing_period=true, use_llm=true, paste_chord="ctrl+v") - no behavior change |
| src/cli/Doctor.cpp:13,15 / Mains.cpp:76,78 / ModelCommand.cpp:14,16 | -Wconversion uint64_t->double | SAFE FIX | `static_cast<double>(bytes)` in HumanSize display math (3 duplicated helpers) |
| src/os/LinuxHotkeyListener.cpp:453 | -Wshadow (`grabs`) | SAFE FIX | local renamed `fresh_grabs` |
| src/os/LinuxHotkeyListener.cpp:569 | -Wconversion KeySym->uint32_t | SAFE FIX | explicit `static_cast<std::uint32_t>` (X11 keysyms fit 32 bits) |
| src/core/Onboarding.cpp:30 | -Wshadow (`json`) | SAFE FIX | lambda param renamed `section` |
| src/os/LinuxTextInjector.cpp:28 | -Wunused-function | NOT DEAD (conditional) | DecodeUtf8 is used only inside `#ifdef LWF_HAVE_XTST`; non-XTST builds flag it unused. `[[maybe_unused]]` + comment |
| src/os/ActiveWindow.cpp:21 | -Wunused-function | dead code | ToLower deleted (internal linkage, unreferenced) |
| src/core/SpokenCommandProcessor.cpp:73 | -Wunused-function | dead code | WordEquals deleted |
| tests/test_transformstore.cpp:29 | -Wunused-function | dead code | StartsWith deleted |

## Documented false positives (not suppressed)

| pattern | sites | verdict |
|---|---|---|
| CWE-457 "use of uninitialized value '<unknown>'" | ~150 hits, ~60 distinct sites (UiBus.h:21, HistoryStore.h:9, Languages.h:16, ISttProvider.h:67, ConfigManager.cpp:23-86, AudioGain.cpp:21/24/35, DictationCleanup.cpp, Doctor.cpp:314-322, tests/* ...) | gcc 14.2 analyzer does not model libstdc++ std::string/vector SSO-union internals; every event trace terminates inside libstdc++ (std::operator+, basic_string::_M_dispose, __str_concat). Spot-checked representative sites (AudioGain.cpp:21 returns std::vector by value; header getter sites are trivial string construction): all are STL-construction noise, not project reads of indeterminate values |
| CWE-775 fd-leak `listen_fd_` TriggerSocket.cpp:151,166 | 2 | Manual audit: `~Server() -> Stop()` closes listen_fd_ + all client fds; every `Start()` error path (path-too-long/bind/listen/SetNonBlocking) closes and resets to -1. Runtime evidence: docs/agent-ops/20261219-ubuntu-prod-le/trigger-probe.txt (socket unlinked, clean shutdown). Analyzer loses fd ownership through member fields |
| CWE-122 heap-buffer-overflow json.hpp:1228 | inlined via SnippetStore.cpp | Third-party (nlohmann json, FetchContent dep) - excluded from the sweep by design; known analyzer limitation on its inline allocators |
| -fanalyzer exclusions | src/core/AppContextResolver.cpp, src/core/HotkeyBinding.cpp | Compiler-side, not code defects: (a) gcc 14.2 -fanalyzer path-explodes on libstdc++ <regex> machinery, cc1plus OOM-killed >3.4 GB RSS on this 3 GB box (attempts 1-3 logs); (b) reproduced cc1plus SEGFAULT ICE on HotkeyBinding.cpp 1.6 s in at 254 MB (not OOM). Both TUs still compiled with the full strict -Wall -Wextra -Wpedantic -Wconversion -Wshadow set (AppContextResolver findings above came from that pass) |

## Verification

- Rebuild of `build-analyzer/` after fixes: the 11 fixed findings no longer
  emitted (see analyzer-rebuild-after-fixes.txt).
- `scripts/light-gates.sh`: ALL GREEN (light-gates-after.txt) - G1 0
  warnings, G2 lwf-tests passed, G4, privacy, smoke banner, daemon
  headless smoke.
