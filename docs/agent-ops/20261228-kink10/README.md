# KINK-10 revival — Windows GUI compile (LWF_GUI=ON)

Branch: fix/kink10-windows-gui-revival (worktree wt-kink10)

## Scope decision (user-approved strategy: ONE repo, both platforms)
Combined codebase — the repo's own design (LWF_GUI gated behind WIN32 + the option),
not a separate Windows repo. A second repo would drift from the portable core again;
the drift that produced KINK-10 happened INSIDE one repo and the fix is keeping the
UI tree compiling against the same core the Linux port maintains.

## The 12 reported src/main.cpp errors — all fixed
1-4. IEngineSink not declared + override-on-non-virtual -> #include "core/IEngineSink.h"
5. TonePlayer unknown -> ToneGenerator::TonePlayer (the class is namespaced)
6. lwf::EngineSettings -> global EngineSettings (core/EngineTypes.h)
7. RealClock undeclared -> #include "core/IClock.h"
8-9. SileroVadProvider undeclared -> #include "vad/SileroVadProvider.h"
10. DictationEngine unknown -> #include "core/DictationEngine.h"
11. SW_SHOWNORMAL undeclared -> #include <windows.h> + <shellapi.h>
12. (+ follow-on) the Linux-port restructure dropped the DictationFSM fsm; instance from the Windows branch — restored

## Page ports (KINK-10 inventory items)
- Overlay.cpp: MONITORINFOW -> MONITORINFO (the W alias is MSVC-SDK-only; mingw/zig has the un-suffixed name; GetMonitorInfoW takes LPMONITORINFO on both)
- DictionaryPage: in-place PersonalDictionary::Reload -> explicit on_engine_refresh callback seam (ApplySettings is the live-refresh path at HEAD)
- HistoryPage: ctor-carried history path + std::time for the export stamp (Path()/NowSeconds() removed)
- ProfilesPage: read-only profile inspector (+ the one sanctioned core addition: AppContextResolver::ProfileNames() const getter)
- SnippetsPage: read-only browser with search + warnings surface + honest managed-file notes
- InsightsPage: rebuilt on StatsStore::Snapshot + lwf::CalendarLevel + lwf::Wpm
- TransformsPage: engine-diff machinery -> ctor-injected TransformManager + local before/after diff

## Verification: zig x86_64-windows-gnu (G3's Windows proxy), ALL 13 Windows-facing TUs
