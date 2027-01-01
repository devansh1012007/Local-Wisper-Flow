cmake_minimum_required(VERSION 3.16)

project(LocalWisperFlow VERSION 0.1.0 LANGUAGES C CXX)

if(WIN32)
    add_compile_definitions(_USE_MATH_DEFINES)
    # windows.h defines global min/max macros unless NOMINMAX is defined,
    # which breaks std::min/std::max in any translation unit that pulls in
    # windows.h (e.g. glfw3native.h -> windows.h). Define it project-wide,
    # the same guard already used per-file in src/os/*.cpp.
    add_compile_definitions(NOMINMAX)
endif()

set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING
    "Compat shim: vendored deps declare pre-3.5 minimums which CMake >= 4 rejects")

# Local WisperFlow Windows resources (exe icon + VERSIONINFO). Generated from
# assets/app.rc.in so FileVersion/ProductVersion come from project(VERSION)
# - the single version source (docs/RELEASE.md). The .rc references the
# icon by absolute path (RC quoted paths resolve relative to the .rc file,
# and the generated file lives in the build dir).
set(LWF_ASSETS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets")
configure_file("${LWF_ASSETS_DIR}/app.rc.in"
               "${CMAKE_CURRENT_BINARY_DIR}/LocalWisperFlow.rc" @ONLY)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LWF_BUILD_FULL "Build the full app with whisper/llama/onnx providers" OFF)
# Followups-4 ("cmd opens when I run the app"): the full app is a GUI
# subsystem executable - no console window. Keep the console only for
# debugging sessions where stdout/stderr on a terminal is wanted.
option(LWF_CONSOLE "Attach a console window to the full app (debug builds)" OFF)
if(WIN32)
    set(LWF_BUILD_FULL ON CACHE BOOL "" FORCE)
endif()

# R24-1 / KINK-10 (revival 2026-12-28): the WIN32 GUI frontend (MainWindow,
# Overlay, pages, theme, widgets) compiles again - the pages were ported to
# the current portable-core APIs (read-only where the core is read-only:
# profile inspection, snippet browsing, StatsStore-based insights,
# TransformManager-run transforms; see docs/agent-ops/20261228-kink10/) and
# src/main.cpp's _WIN32 bridge was restored (IEngineSink/IClock/DictationEngine/
# SileroVadProvider includes, ToneGenerator::TonePlayer, global EngineSettings,
# windows.h/shellapi.h, the FSM instance). LWF_GUI still gates the GUI sources
# and their glfw/imgui/OpenGL deps out of the default graph; the compile proof
# is ci.yml's windows-gu leg (MSVC, LWF_GUI=ON, the pre-2026-12-21 app-build
# sequence) plus the zig x86_64-windows-gnu sweep of all 13 Windows-facing TUs
# (evidence: docs/agent-ops/20261228-kink10/zig-sweep.log). Honesty limits
# (unchanged): no runtime/visual verification is claimed - G-W stays
# "pending: no Windows box" - and the Windows PACKAGING in
# .github/workflows/release.yml stays parked as a follow-up.
option(LWF_GUI "Build the Windows GUI frontend (KINK-10 revival: compiles; runtime unverified)" OFF)

include(FetchContent)

# Threads for the portable core (engine worker, hotkey threads). No-op on
# Windows, required on Linux.
find_package(Threads REQUIRED)

FetchContent_Declare(
    json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.12.0
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(json)

FetchContent_Declare(
    doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG        v2.4.12
    GIT_SHALLOW    TRUE
)
# The test framework must never leak into the .deb (P2-8).
set(DOCTEST_NO_INSTALL ON)
FetchContent_MakeAvailable(doctest)

# D-1 (R24-5, review 2026-12-21): project-wide -Wall -Wextra on OUR targets
# only. FetchContent deps keep their own warning posture (the G1 gate
# already excludes _deps lines); MSVC legs are unaffected (GNU/Clang-only).
function(lwf_enable_warnings tgt)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${tgt} PRIVATE -Wall -Wextra)
    endif()
endfunction()

set(LWF_CORE_SOURCES
    src/core/AppContextResolver.cpp
    src/core/AtomicFile.cpp
    # CR (review 2026-12-21, RV-L handoff): DictionaryStore + Utf8 live in
    # lwf_core so the gated-off WIN32 GUI (LWF_GUI) links when revived - the
    # pages reference both. They stay in lwf_tests' direct list too (same
    # pattern as the other D-9 subjects; the direct object wins).
    src/core/DictionaryStore.cpp
    src/core/Utf8.cpp
    # Post-fix wave FB (W03-1): the engine consumes the hallucination filter,
    # so WhisperText is core now - same dual-list pattern as DictionaryStore.
    src/core/WhisperText.cpp
    src/core/AudioGain.cpp
    src/core/CommandModeController.cpp
    src/core/ConfigManager.cpp
    src/core/ConsentGate.cpp
    # Issue #40: pure opt-out seam for attaching dictionary terms to cloud
    # STT requests (no I/O; providers stay in src/stt/cloud).
    src/core/CloudKeyterms.cpp
    src/core/SttRouter.cpp
    # Issue #54: the routing status record + renderers shared by the router
    # sink, StatsStore persistence, the CLI status row and the TUI overlay.
    src/core/SttEngineStatus.cpp
    # CR (review 2026-12-21, R19-1): compile the OpenRouter LLM layer into
    # lwf_core so it cannot rot unwired again (header-injection only - the
    # provider is constructed by callers with an IHttpTransport; still not
    # wired into any main, see plan D-3).
    src/llm/OpenRouterProvider.cpp
    src/llm/OpenRouterModels.cpp
    src/stt/cloud/ClipSplitter.cpp
    src/stt/cloud/WavEncoder.cpp
    src/stt/cloud/MultipartBuilder.cpp
    src/stt/cloud/GnaniRequest.cpp
    src/stt/cloud/GnaniResponse.cpp
    src/stt/cloud/GnaniProvider.cpp
    src/stt/cloud/HttpStatus.cpp
    src/stt/cloud/LanguageMap.cpp
    src/stt/cloud/ProviderLanguages.cpp
    src/stt/cloud/ElevenLabsRequest.cpp
    src/stt/cloud/ElevenLabsResponse.cpp
    src/stt/cloud/ElevenLabsProvider.cpp
    src/stt/cloud/MuseRequest.cpp
    src/stt/cloud/MuseResponse.cpp
    src/stt/cloud/MuseProvider.cpp
    # Issue #38: portable retry + utterance-deadline decorator around any
    # IHttpTransport (the providers call BeginUtterance at their clip-loop
    # start; main wraps the real client with it).
    src/stt/cloud/RetryingTransport.cpp
    src/core/DictationCleanup.cpp
    src/core/DictationEngine.cpp
    src/core/CrashReporter.cpp
    src/core/DictationFSM.cpp
    src/core/ErrorCode.cpp
    src/core/HotkeyBinding.cpp
    src/core/HotkeyTracker.cpp
    src/core/HistoryStore.cpp
    src/core/IClock.cpp
    src/core/InjectorDecorators.cpp
    src/core/Languages.cpp
    src/core/Log.cpp
    src/core/PersonalDictionary.cpp
    src/core/OverlayModel.cpp
    src/core/PathResolver.cpp
    src/core/RateLimiter.cpp
    src/core/SpokenCommandProcessor.cpp
    src/core/Onboarding.cpp
    src/core/StreamingDictation.cpp
    # P2-4/P2-10: usage counters + message catalog are portable core - the
    # daemon, doctor/status/report and the notifier consume them.
    src/core/StatsStore.cpp
    src/core/MessageCatalog.cpp
    src/core/SettingsStore.cpp
    src/core/SettingsUiModel.cpp
    src/core/Sha256.cpp
    src/core/SnippetStore.cpp
    src/core/TextPipeline.cpp
    src/core/ToneGenerator.cpp
    src/core/TransformManager.cpp
    src/core/UiBus.cpp
    # Issue #29: MicPreview (onboarding mic meter) is portable and depends
    # only on the IAudioCapture interface (unlike MiniaudioCapture, which is
    # FULL-build only), so the light build compiles it too - the WIN32
    # wizard wiring and the lwf_tests fake-driven tests both consume it.
    src/audio/MicPreview.cpp
    # Issue #49: the VAD calibration pure core + the IAudioCapture/IClock
    # capture harness are portable the same way - fakes drive the tests,
    # FULL builds feed the harness a MiniaudioCapture from the calibrate CLI.
    src/core/VadCalibration.cpp
    src/audio/VadCalibrator.cpp
    # Issue #50: the local DSP stage (noise suppression + AGC) is portable
    # pure signal math (FFT spectral subtraction + adaptive gain; no
    # miniaudio, no file writes, no network) - the engine consumes it in
    # lwf_core, the tests drive it with synthetic vectors, the FULL build
    # runs it on the real capture stream.
    src/audio/Dsp.cpp
)

add_library(lwf_core STATIC ${LWF_CORE_SOURCES})
target_include_directories(lwf_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(lwf_core PUBLIC LWF_APP_VERSION="${PROJECT_VERSION}")
target_link_libraries(lwf_core PUBLIC nlohmann_json::nlohmann_json Threads::Threads)
lwf_enable_warnings(lwf_core)

add_executable(local-wisper-flow src/main.cpp src/os/ActiveWindow.cpp src/os/CrashHandler.cpp src/os/DataDir.cpp src/os/WindowStyles.cpp)
target_link_libraries(local-wisper-flow PRIVATE lwf_core)
lwf_enable_warnings(local-wisper-flow)
# Branding (followups-6): ship as LocalWisperFlow.exe on Windows - the release chain
# (release.yml, package_windows.ps1, lwf.iss) expects build/Release/LocalWisperFlow.exe.
# The CMake target keeps the historical local-wisper-flow name - scripts, CI
# and docs build the target name; only the produced Windows binary is renamed.
# Linux keeps the local-wisper-flow binary name: ci.yml smoke steps,
# docs/UBUNTU_*.md and the test matrix all reference it (UP-B2 follow-up).
if(WIN32)
    set_target_properties(local-wisper-flow PROPERTIES OUTPUT_NAME LocalWisperFlow)
endif()

# --- Linux platform layer (plan 2026-11-21, change C01) ---------------------
# The daemon/TUI sources build on every Linux system; X11 (hotkey), Xtst
# (direct typing) and ncurses (TUI) are probed and optional so a configure on
# a minimal box still produces a working daemon with graceful degradation
# (clipboard-only injection, no TUI, documented in docs/UBUNTU_DEPS.md).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Lane LE (P2-1..P2-7): the CLI product surface - doctor, status, report,
    # setup, model, autostart, trigger. Pure layers live in their own TUs so
    # the test binary links them; Mains.cpp (input gathering + printing) and
    # LinuxDownloader.cpp (the only new network surface, D-4) are app-only.
    set(LWF_LINUX_SOURCES
        src/cli/Autostart.cpp
        src/cli/CalibrateCommand.cpp
        src/cli/Doctor.cpp
        # Issue #86: dictionary/snippet/history CLI (the library command
        # layer) - also registered into lwf_tests below.
        src/cli/LibraryCommand.cpp
        src/cli/Mains.cpp
        src/cli/ModelCommand.cpp
        src/cli/SetupFlow.cpp
        src/cli/StatusCommand.cpp
        # Issue #54: `stt test` - the provider test button's pure layers (the
        # app glue SttTestMain lives in Mains.cpp, app-only).
        src/cli/SttCommand.cpp
        src/cli/SttTest.cpp
        src/cli/TriggerSocket.cpp
        src/stt/cloud/LinuxCloudFactory.cpp
        # #48 (mic picker): the portable capture-device enumeration seam -
        # compiled into the app in BOTH build flavors so doctor, setup and
        # the TUI pickers share one function. FULL builds (the define below
        # plus the miniaudio link) enumerate; light builds compile the
        # honest empty list.
        src/audio/CaptureDevices.cpp
        src/os/LinuxDownloader.cpp
        src/os/LinuxKeysym.cpp
        src/os/LinuxHotkeyBindings.cpp
        src/os/LinuxHotkeyCapture.cpp
        # Issue #81: the daemon -> TUI learn-outcome file (Xlib-free; the
        # daemon writes it, the TUI reads it).
        src/os/LinuxLearnStatus.cpp
        src/os/LinuxProcess.cpp
        src/os/LinuxNotifier.cpp
        src/os/LinuxPlatform.cpp
        src/os/LinuxSelectionCapture.cpp
        # Issue #141: the SIGHUP reload-scope log line, derived from the
        # schema's hot_apply flags (Xlib-free; tested in the Linux test block).
        src/os/LinuxReloadScope.cpp
        src/os/LinuxHotkeyEvdev.cpp
        src/os/LinuxHotkeyPortal.cpp
        src/os/LinuxTextInjector.cpp
        src/os/LinuxTray.cpp
        src/os/SingleInstance.cpp
        # Issue #78: the Xlib-free "binary replaced on disk" probe behind the
        # daemon's upgrade restart hint (packaging/debian/postinst is the
        # other half).
        src/os/LinuxDaemonUpgrade.cpp
        src/os/LinuxAudioDevices.cpp
        src/os/LinuxSecrets.cpp
        src/os/LinuxCleanupPrompts.cpp
        src/cli/CliAlias.cpp
        src/os/LinuxRestart.cpp
        src/ui/tui/SettingsMenuModel.cpp
    )

    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(LIBSYSTEMD QUIET libsystemd)
    endif()
    if(LIBSYSTEMD_FOUND)
        message(STATUS "libsystemd found: Wayland GlobalShortcuts portal hotkey enabled")
    else()
        message(STATUS "libsystemd not found: GlobalShortcuts portal hotkey degrades to evdev/trigger socket")
    endif()

    # P2-2 (D-4): the model downloader is the only libcurl consumer; when
    # the dev headers are absent it degrades to an honest refusal (see
    # docs/UBUNTU_DEPS.md).
    find_package(CURL QUIET)
    if(CURL_FOUND)
        message(STATUS "libcurl found: model install downloads enabled")
    else()
        message(STATUS "libcurl not found: `model install` degrades with a message "
                       "(install libcurl4-openssl-dev and rebuild for downloads)")
    endif()

    find_package(X11 QUIET)
    if(X11_FOUND)
        list(APPEND LWF_LINUX_SOURCES src/os/LinuxHotkeyListener.cpp)
        # Issue #63: the in-process X11 CLIPBOARD owner (Xlib glue around the
        # portable decisions in src/os/X11SelectionPolicy.h). App only: the
        # tests pin the policy header and drive the injector through the
        # LinuxSelectionOwner seam instead.
        list(APPEND LWF_LINUX_SOURCES src/os/X11SelectionOwner.cpp)
    else()
        message(STATUS "X11 not found: global hotkey (X11) and XTest injection are disabled")
    endif()

    if(X11_Xtst_FOUND)
        message(STATUS "Xtst found: direct-typing injection enabled")
    endif()

    # The TUI emits UTF-8 labels and user-entered text. Force FindCurses
    # to select ncursesw rather than the narrow ncurses ABI; a narrow build
    # cannot correctly measure/render multibyte characters even with locale.
    set(CURSES_NEED_WIDE TRUE)
    find_package(Curses QUIET)
    if(CURSES_FOUND)
        message(STATUS "wide-character ncurses found: building the Unicode TUI")
        list(APPEND LWF_LINUX_SOURCES src/ui/tui/TuiApp.cpp)
    else()
        message(STATUS "wide-character ncursesw not found: Unicode TUI disabled (banner mode only)")
    endif()

    target_sources(local-wisper-flow PRIVATE ${LWF_LINUX_SOURCES})
    if(LIBSYSTEMD_FOUND)
        target_compile_definitions(local-wisper-flow PRIVATE LWF_HAVE_SDBUS=1)
        target_include_directories(local-wisper-flow PRIVATE ${LIBSYSTEMD_INCLUDE_DIRS})
        target_link_libraries(local-wisper-flow PRIVATE ${LIBSYSTEMD_LIBRARIES})
    endif()
    if(CURL_FOUND)
        target_compile_definitions(local-wisper-flow PRIVATE LWF_HAVE_CURL)
        target_include_directories(local-wisper-flow PRIVATE ${CURL_INCLUDE_DIRS})
        target_link_libraries(local-wisper-flow PRIVATE ${CURL_LIBRARIES})
        # Issue #55: the cloud STT transport joins the curl-gated app
        # sources (the same LWF_HAVE_CURL optionality as LinuxDownloader
        # above) - without libcurl the daemon keeps its honest local-only
        # degrade. The providers themselves are portable lwf_core code;
        # only this transport was Windows-only (WindowsHttpClient). The
        # pure transfer-shaping seam in CurlHttpClient.h compiles into
        # lwf_tests (see tests/curl_http_client_test.cpp) without libcurl;
        # the curl-backed .cpp stays app-only, the LinuxDownloader split.
        target_sources(local-wisper-flow PRIVATE src/stt/cloud/CurlHttpClient.cpp)
    endif()
    if(X11_FOUND)
        target_include_directories(local-wisper-flow PRIVATE ${X11_INCLUDE_DIR})
        target_compile_definitions(local-wisper-flow PRIVATE LWF_HAVE_X11)
        target_link_libraries(local-wisper-flow PRIVATE ${X11_LIBRARIES})
        if(X11_Xtst_FOUND)
            target_compile_definitions(local-wisper-flow PRIVATE LWF_HAVE_XTST)
            target_link_libraries(local-wisper-flow PRIVATE ${X11_Xtst_LIB})
        endif()
    endif()
    if(CURSES_FOUND)
        target_include_directories(local-wisper-flow PRIVATE ${CURSES_INCLUDE_DIRS})
        target_compile_definitions(local-wisper-flow PRIVATE LWF_HAVE_CURSES)
        target_link_libraries(local-wisper-flow PRIVATE ${CURSES_LIBRARIES})
    endif()

    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(LIBSYSTEMD QUIET libsystemd)
        pkg_check_modules(DBUS QUIET dbus-1)
    endif()
    if(LIBSYSTEMD_FOUND)
        message(STATUS "libsystemd found: Wayland RemoteDesktop portal auto-paste enabled")
        target_include_directories(local-wisper-flow PRIVATE ${LIBSYSTEMD_INCLUDE_DIRS})
        target_compile_definitions(local-wisper-flow PRIVATE LWF_HAVE_SDBUS)
        target_link_libraries(local-wisper-flow PRIVATE ${LIBSYSTEMD_LIBRARIES})
    else()
        message(STATUS "libsystemd not found: Wayland auto-paste uses ydotool/clipboard fallback "
                       "(install libsystemd-dev and rebuild for XDG RemoteDesktop portal)")
    endif()
    if(DBUS_FOUND)
        message(STATUS "libdbus-1 found: StatusNotifierItem tray indicator enabled")
        target_include_directories(local-wisper-flow PRIVATE ${DBUS_INCLUDE_DIRS})
        target_compile_definitions(local-wisper-flow PRIVATE LWF_HAVE_DBUS)
        target_link_libraries(local-wisper-flow PRIVATE ${DBUS_LIBRARIES})
    else()
        message(STATUS "libdbus-1 not found: StatusNotifierItem tray indicator disabled "
                       "(install libdbus-1-dev and rebuild to enable)")
    endif()
endif()

enable_testing()

add_executable(lwf_tests
    src/os/ActiveWindow.cpp
    src/os/CrashHandler.cpp
    src/os/DataDir.cpp
    src/os/WindowStyles.cpp
    # D-9 (UP-N7): subjects that live outside lwf_core compiled directly
    # into the test binary (same pattern as the src/os sources above) so
    # their recovered orphan tests can link. Full disposition (wired /
    # deleted / left un-wired with reasons) in
    # docs/agent-ops/20261202-ubuntu-prod-ld/d9-orphan-tests.txt.
    # (AtomicFile.cpp moved into lwf_core: the 2026-12-21 review wired its
    # UniqueTmpPath/fsync helpers into every store writer.)
    src/core/DictionaryStore.cpp
    src/core/InsightsModel.cpp
    src/core/TextDiff.cpp
    src/core/TransformStore.cpp
    src/core/Utf8.cpp
    src/core/VersionCheck.cpp
    src/core/WhisperText.cpp
    # Issue #54 (windows link, 2026-12-28): the `stt test` pure layers live
    # outside lwf_core; compiled directly into the test binary on every
    # platform (the D-9 orphan pattern) so tests/test_stt_test.cpp links
    # under MSVC too - the Linux-only block below used to be the sole
    # registration and the windows-2022 leg failed LNK2019 on the three
    # lwf::cli::SttTest* symbols.
    src/cli/SttCommand.cpp
    src/cli/SttTest.cpp
    src/stt/cloud/LinuxCloudFactory.cpp
    tests/main.cpp
    tests/test_cleanup.cpp
    # kink 6 (2026-12-19): command-mode coverage restored (D-9 REV-2 debt);
    # subject lives in lwf_core (linked below), no source registration needed.
    tests/test_command.cpp
    tests/test_appcontext.cpp
    tests/test_config_compat.cpp
    tests/consent_test.cpp
    # Issue #40: dictionary-upload opt-out pins (pure seam + schema row).
    tests/test_cloud_keyterms.cpp
    tests/secrets_redaction_test.cpp
    # Issue #37: quiet-point clip splitting pins (ClipSplitter is pure and
    # provider-independent - every provider test keeps its own budget and
    # exact-fit cases).
    tests/clip_splitter_test.cpp
    tests/gnani_provider_test.cpp
    tests/stt_router_test.cpp
    # Issue #54: the `stt test` pure layer (gate refusals, the scripted-
    # transport round-trip, the output lines).
    tests/test_stt_command.cpp
    tests/test_stt_test.cpp
    tests/elevenlabs_provider_test.cpp
    tests/language_map_test.cpp
    tests/muse_provider_test.cpp
    # Issue #38: retry-once + total-deadline wrapper pins (fake inner
    # transport, plus a provider-through-the-wrapper integration case).
    tests/retrying_transport_test.cpp
    # Issue #39: fake-driven pins for the cancel/close bookkeeping state
    # machine (src/stt/cloud/CancelGuard.h - pure seam; the Windows client
    # is its only production consumer and is G3 zig type-checked only).
    tests/test_cancel_guard.cpp
    # Issue #55: the libcurl transport's pure seam (URL/header assembly,
    # timeout mapping, progress-callback cancel decision, error mapping)
    # pinned without libcurl - the header is curl-free by design and the
    # curl-backed .cpp compiles only into the app target.
    tests/curl_http_client_test.cpp
    # Issue #31: the RT->worker SPSC sample transport's own unit pins
    # (ordering across wraparound, drop-new overflow policy, cross-thread
    # transport) - the engine and capture rework build on this component.
    tests/test_audioring.cpp
    # N-3 (review 2026-12-21): the OpenRouter provider was compile-clean but
    # behavior-unpinned - wired test through the IHttpTransport fake seam.
    tests/test_openrouter.cpp
    tests/test_crash.cpp
    tests/test_engine.cpp
    tests/test_speech_runtime_readiness.cpp
    # Issue #53: engine-level pins for the last-recording holder and the
    # Retry event (holder lifecycle, bounded clip, current-provider re-route
    # through a real SttRouter with fakes).
    tests/test_retry.cpp
    tests/test_quiet_speech.cpp
    # Issue #51: fake-driven pins for the silence trim - pure slicing math
    # (SttTrimRange in EngineTypes.h) plus the engine's STT egress points
    # (one-shot buffer, release-hangover tail, first streamed segment).
    tests/test_silence_trim.cpp
    # Issue #50: pins for the local DSP stage - the pure stage (noise
    # suppression convergence/strength monotonicity, AGC bounds and
    # anti-pump, count preservation, determinism) plus the engine's
    # wiring (STT receives the processed stream, the classic session-end
    # flush, the tone-window arithmetic staying valid).
    tests/test_dsp.cpp
    tests/test_worker.cpp
    tests/test_fsm.cpp
    tests/test_gain.cpp
    tests/test_history.cpp
    tests/test_hotkey.cpp
    tests/test_languages.cpp
    tests/test_errors.cpp
    tests/test_log.cpp
    tests/test_dictionary.cpp
    # Issue #24: the dictionary-to-whisper prompt prefix seam
    # (src/stt/DictionaryPrompt.h compiles in every build; the FULL-only
    # LocalWhisperProvider wiring is pinned as source text here because it
    # needs a whisper model to run).
    tests/dictionary_prompt_test.cpp
    tests/test_onboarding.cpp
    tests/test_overlay_settings_ui.cpp
    tests/test_resilience.cpp
    tests/test_privacy.cpp
    tests/test_spoken.cpp
    tests/test_streaming.cpp
    tests/test_settings.cpp
    tests/test_snippets.cpp
    tests/test_tones.cpp
    # Issue #34: TonePlayer shutdown/recovery pins. TonePlayer.cpp itself
    # is miniaudio-dependent and compiles only into the FULL build, so the
    # testable halves (bounded device wait, wake predicate, recovery state
    # machine) were extracted into the portable src/audio/TonePlayerPolicy.h
    # header this file pins - the same pattern as MicPreview (issue #29).
    tests/test_toneplayer_policy.cpp
    # Issue #29: fake-driven pins for the onboarding mic preview meter
    # (MicPreview itself lives in lwf_core; the subject is portable, so the
    # file registers unconditionally).
    tests/test_micpreview.cpp
    # Issue #49: fake-driven pins for the VAD calibration core (math,
    # verdicts, clamps), the capture harness (FakeAudioCapture +
    # FakeClock) and the engine's live threshold apply seam - all portable
    # subjects, so they register unconditionally like test_micpreview.
    tests/test_vadcalibration.cpp
    tests/test_vadcalibrator.cpp
    tests/test_transform.cpp
    tests/test_uibus.cpp
    # D-9 (UP-N7): orphan test files wired back into lwf_tests - each
    # compiles against current HEAD and all its cases pass; preroll_test
    # and test_history_page only need header-inline subjects.
    # CR (review 2026-12-21, R22-1/R23-1/R23-2): three more orphan test
    # files wired in - apppaths_test needs AppPaths.cpp compiled here
    # (it was in no target at all).
    src/os/AppPaths.cpp
    tests/apppaths_test.cpp
    tests/fsm_test.cpp
    tests/preroll_test.cpp
    tests/test_atomicfile.cpp
    tests/test_chunked.cpp
    tests/test_history_page.cpp
    tests/test_insights.cpp
    tests/test_textdiff.cpp
    tests/test_tone_volume_live.cpp
    tests/test_transformstore.cpp
    tests/test_versioncheck.cpp
    tests/utf8_test.cpp
    tests/whisperfilter_test.cpp
    # FJ (post-fix review 2026-12-21): pinned-name registrations for the
    # parallel fix agents - FG (src/stt cloud + SttRouter/StreamingDictation)
    # and FT (tests) create their regression files under these exact names;
    # portable subjects, so they register unconditionally (every platform
    # that builds lwf_tests compiles them).
    tests/test_fix_fg.cpp
    tests/test_fix_ft.cpp
    # #23: LocalProviderStack regression pin - the extracted local-chain
    # adapter must forward TranscribeWithPrompt to the wrapped stt provider
    # (the IInferenceProvider default silently dropped the streaming
    # prompt). Compiles the header directly against tests/Fakes.h.
    tests/local_provider_stack_test.cpp
    # Issue #63: the Xlib-free decisions of the in-process X11 CLIPBOARD
    # owner (target negotiation, text encoding, restore-after-paste policy).
    # Portable by design so lwf_tests pins them without an X server.
    tests/test_x11_selection_policy.cpp
    tests/test_provider_languages.cpp
    tests/test_model_sleep.cpp
)
target_include_directories(lwf_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(lwf_tests PRIVATE LWF_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(lwf_tests PRIVATE lwf_core doctest::doctest)
lwf_enable_warnings(lwf_tests)
add_test(NAME lwf-tests COMMAND lwf_tests WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

# Linux platform unit tests (plan 2026-11-21, changes C03-C07): compiled
# without the X11/Xtst defines so they exercise the portable paths (keysym
# tables, subprocess runner, session detection, clipboard tool choice, menu
# model) on any Linux box.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Lane LE pure layers (P2-1..P2-10): the doctor diagnosis, status/report
    # rendering + redaction, model catalog state, setup helpers, autostart
    # unit content and trigger parsing are unit-tested headless. Mains.cpp
    # stays app-only. LinuxDownloader.cpp compiles here WITHOUT LWF_HAVE_CURL
    # (the app target keeps that define) so its pure resume/preflight
    # helpers (D-11/R15-6, D-1) are testable without libcurl; the
    # curl-backed surface stays app-only.
    target_sources(lwf_tests PRIVATE
        src/cli/Autostart.cpp
        src/cli/CalibrateCommand.cpp
        src/cli/Doctor.cpp
        # Issue #86: the library command layer links from the test binary
        # (DictionaryStore/HistoryStore/SnippetStore are lwf_core subjects).
        src/cli/LibraryCommand.cpp
        src/cli/ModelCommand.cpp
        src/cli/SetupFlow.cpp
        src/cli/StatusCommand.cpp
        # (src/cli/SttTest.cpp moved up into the portable lwf_tests list -
        # the #54 pure layers must link on Windows too.)
        src/cli/TriggerSocket.cpp
        tests/test_message_catalog.cpp
        tests/test_doctor.cpp
        tests/test_statsstore.cpp
        tests/test_status_report.cpp
        # FA (post-fix review 2026-12-21): the P0 regression pin - a
        # read-only HistoryStore construction must leave history.jsonl
        # untouched - plus the report redaction wiring and the CLI fixes
        # (U2-U10, W08-3/W08-4 helpers).
        tests/test_report_redaction.cpp
        # FH (post-fix review 2026-12-21): FB/FC cluster regression pins
        # (engine-settings contract, stores) - registered next to FA's
        # block above; the parallel fix agents create them under these
        # pinned names.
        tests/test_fix_fb.cpp
        tests/test_fix_fc.cpp
        tests/test_cli_autostart.cpp
        # Issue #49: the calibrate command's pure helpers (report
        # formatting, the persistence policy) + the TUI/schema hot-apply
        # pins for the calibration's "applies live" contract.
        tests/test_calibrate.cpp
        tests/test_model_command.cpp
        tests/test_setup_flow.cpp
        tests/test_library_command.cpp
        tests/test_trigger_socket.cpp
        src/os/LinuxKeysym.cpp
        src/os/LinuxHotkeyBindings.cpp
        src/os/LinuxHotkeyCapture.cpp
        src/os/LinuxProcess.cpp
        src/os/LinuxNotifier.cpp
        src/os/LinuxHotkeyEvdev.cpp
        src/os/LinuxHotkeyPortal.cpp
        src/os/LinuxTextInjector.cpp
        src/os/LinuxTray.cpp
        src/os/SingleInstance.cpp
        # Issue #81: the learn-outcome file's format, session deadline and
        # 0600 atomic writer (Xlib-free, so it is tested here).
        src/os/LinuxLearnStatus.cpp
        # Issue #141: the reload-scope formatter (pure, Xlib-free).
        src/os/LinuxReloadScope.cpp
        # D-11/D-1 (review 2026-12-21): downloader helpers compiled into the
        # tests WITHOUT LWF_HAVE_CURL - see the block comment above.
        src/os/LinuxDownloader.cpp
        # #48 (mic picker): the enumeration seam + its light-build degrade
        # pin, and the engine mic-switch tests (FakeAudioCapture drives both
        # through the test harness in tests/EngineHarness.h).
        src/audio/CaptureDevices.cpp
        tests/test_micpicker.cpp
        src/ui/tui/SettingsMenuModel.cpp
        tests/test_linux_platform.cpp
        tests/test_linux_keysym.cpp
        src/os/LinuxSelectionCapture.cpp
        tests/test_linux_selection_capture.cpp
        tests/test_linux_hotkey_bindings.cpp
        tests/test_linux_hotkey_capture.cpp
        tests/test_linux_process.cpp
        # Issue #78: the Xlib-free "binary replaced on disk" probe behind the
        # daemon's upgrade restart hint plus its predicate pins, and the
        # postinst harness (fake /run/user tree + recording fake systemctl).
        src/os/LinuxDaemonUpgrade.cpp
        tests/test_linux_daemon_upgrade.cpp
        src/os/LinuxAudioDevices.cpp
        src/os/LinuxSecrets.cpp
        src/os/LinuxCleanupPrompts.cpp
        src/cli/CliAlias.cpp
        src/os/LinuxRestart.cpp
        tests/test_linux_audio_devices.cpp
        tests/test_linux_secrets_and_alias.cpp
        tests/test_linux_restart.cpp
        tests/test_postinst.cpp
        tests/test_linux_evdev.cpp
        tests/test_linux_hotkey_portal.cpp
        tests/test_linux_hotkey_x11.cpp
        tests/test_linux_injector.cpp
        tests/test_linux_notifier.cpp
        tests/test_linux_tray.cpp
        tests/test_linux_downloader.cpp
        tests/test_linux_learn_status.cpp
        tests/test_datadir_permissions.cpp
        tests/test_singleinstance.cpp
        # Issue #141: the daemon's reload-scope line follows the schema's
        # hot_apply flags (privacy switches reported live).
        tests/test_linux_reload_scope.cpp
        tests/test_tui_model.cpp
        # Issue #89: the architecture selection of the ONNX Runtime installer
        # (dry-run flags + a fake uname on PATH) and the Debian package
        # architecture mapping (cmake/DebianPackageArch.cmake run through
        # `cmake -P`) - both Linux packaging concerns.
        tests/test_install_deps_arch.cpp
        tests/test_deb_package_arch.cpp
        # Issue #87: the Linux daemon's app-profile wiring (pure functions over
        # the core resolver, driven through a fake IActiveWindow).
        tests/test_linux_app_profiles.cpp
    )
    # Issue #87: the X11 glue lwf_tests cannot reach (it builds without
    # LWF_HAVE_X11): the focused window's WM_CLASS (os/ActiveWindow.cpp) and
    # the XTest paste chord (os/LinuxTextInjector.cpp), exercised against a
    # real X server. The cases need DISPLAY (Xvfb is enough); without one they
    # report the skip and pass, so headless CI stays green.
    if(X11_FOUND AND X11_Xtst_FOUND)
        add_executable(lwf_x11_tests
            tests/main.cpp
            tests/test_active_window_x11.cpp
            src/os/ActiveWindow.cpp
            src/os/LinuxNotifier.cpp
            src/os/LinuxProcess.cpp
            src/os/LinuxTextInjector.cpp
            src/os/X11SelectionOwner.cpp
        )
        target_include_directories(lwf_x11_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}" ${X11_INCLUDE_DIR})
        target_compile_definitions(lwf_x11_tests PRIVATE LWF_HAVE_X11 LWF_HAVE_XTST)
        target_link_libraries(lwf_x11_tests PRIVATE lwf_core doctest::doctest
            ${X11_LIBRARIES} ${X11_Xtst_LIB})
        lwf_enable_warnings(lwf_x11_tests)
        add_test(NAME lwf-x11-tests COMMAND lwf_x11_tests
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    # The cmake that configured this build, for tests/test_deb_package_arch.cpp
    # (resolved at build time, not through the test-time PATH).
    target_compile_definitions(lwf_tests PRIVATE LWF_CMAKE_COMMAND="${CMAKE_COMMAND}")
endif()

add_executable(lwf-bench bench/lwf_bench.cpp)
target_link_libraries(lwf-bench PRIVATE lwf_core)
lwf_enable_warnings(lwf-bench)

# Issue #50: the DSP stage's offline benchmark - deterministic synthetic
# noisy speech (sine bursts + band noise + white floor), measuring SNR
# delta per strength, AGC gain behavior and per-call latency percentiles.
# This is the "benchmarked before enabling" evidence the issue asks for;
# word-error-rate needs a real speech corpus this repo does not have (see
# docs/BENCHMARKS.md for the honest statement).
add_executable(lwf-dsp-bench bench/lwf_dsp_bench.cpp)
target_link_libraries(lwf-dsp-bench PRIVATE lwf_core)
lwf_enable_warnings(lwf-dsp-bench)

add_executable(lwf-cloud-bench bench/lwf_cloud_bench.cpp)
target_link_libraries(lwf-cloud-bench PRIVATE lwf_core)
lwf_enable_warnings(lwf-cloud-bench)

if(LWF_BUILD_FULL)
    set(LLAMA_TAG      b10603)
    set(LLAMA_JOBS     4)
    set(LLAMA_INSTALL  "${CMAKE_BINARY_DIR}/llama-install")
    set(LLAMA_URL "https://github.com/ggml-org/llama.cpp/archive/refs/tags/${LLAMA_TAG}.tar.gz"
        CACHE STRING "llama.cpp source tarball (override with file:// for offline builds)")
    # W10-3 (post-fix review 2026-12-21): the default URL resolves a MUTABLE
    # tag ref - a moved b10603 tag would silently change the fetched tree
    # (the same R26-1 concern scripts/fetch_deps.sh documents for grpc). Pin
    # the sha256 that manifest verified for this exact URL; scripts/
    # fetch_deps.sh is the source of truth - bumping the tag means
    # recomputing the hash there AND here. A local LLAMA_URL override
    # (file:// offline recipe) is exempt: that recipe verifies its own
    # cache tarball's hash, and the rebuilt bundle is not byte-identical to
    # the GitHub archive.
    set(LLAMA_URL_DEFAULT "https://github.com/ggml-org/llama.cpp/archive/refs/tags/${LLAMA_TAG}.tar.gz")
    set(LLAMA_EP_URL_ARGS
        URL               ${LLAMA_URL}
        DOWNLOAD_NAME     llama-${LLAMA_TAG}.tar.gz
    )
    if(LLAMA_URL STREQUAL "${LLAMA_URL_DEFAULT}")
        list(APPEND LLAMA_EP_URL_ARGS
            URL_HASH SHA256=7a319224f291d4c533e634aa861ed9407f5287d06424212830ff7444db5a578b)
    endif()

    if(WIN32 AND NOT MSVC)
        set(LLAMA_GGML_FLAGS -DGGML_NATIVE=OFF -DGGML_OPENMP=OFF)
    else()
        set(LLAMA_GGML_FLAGS "")
    endif()

    include(ExternalProject)
    set(LLAMA_CMAKE_ARGS
        -DCMAKE_BUILD_TYPE=Release
        -DBUILD_SHARED_LIBS=OFF
        -DLLAMA_BUILD_EXAMPLES=OFF
        -DLLAMA_BUILD_TESTS=OFF
        -DLLAMA_BUILD_SERVER=OFF
        -DLLAMA_BUILD_TOOLS=OFF
        -DLLAMA_BUILD_COMMON=OFF
        -DLLAMA_BUILD_APP=OFF
        -DLLAMA_CURL=OFF
    )
    if(CMAKE_TOOLCHAIN_FILE)
        list(APPEND LLAMA_CMAKE_ARGS "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}")
    endif()

    ExternalProject_Add(
        llama_ext
        ${LLAMA_EP_URL_ARGS}
        PREFIX            "${CMAKE_BINARY_DIR}/llama-ext"
        CMAKE_ARGS        ${LLAMA_CMAKE_ARGS} ${LLAMA_GGML_FLAGS}
            -DCMAKE_INSTALL_PREFIX=${LLAMA_INSTALL}
        BUILD_COMMAND  ${CMAKE_COMMAND} --build . --config Release --parallel ${LLAMA_JOBS}
        INSTALL_COMMAND ${CMAKE_COMMAND} --install . --config Release
        BUILD_BYPRODUCTS "${LLAMA_INSTALL}/lib/${CMAKE_STATIC_LIBRARY_PREFIX}llama${CMAKE_STATIC_LIBRARY_SUFFIX}"
    )

    if(EXISTS "${LLAMA_INSTALL}/lib/cmake/llama/llama-config.cmake")
        list(PREPEND CMAKE_PREFIX_PATH "${LLAMA_INSTALL}")
        find_package(ggml REQUIRED PATHS "${LLAMA_INSTALL}" NO_DEFAULT_PATH)
        find_package(llama REQUIRED PATHS "${LLAMA_INSTALL}" NO_DEFAULT_PATH)
        set(LLAMA_READY TRUE)
        # UP-B4 phase-2 fix: whisper.cpp v1.9.3 guards its ggml wiring with
        # `if (NOT TARGET ggml)` (plain name) and links `whisper PUBLIC ggml`.
        # ggml's installed config only defines the namespaced ggml::ggml, so
        # without a plain-name target here whisper.cpp.o compiled with no ggml
        # include path at all (fatal error: ggml.h) and the alias created by
        # patches/whisper-v1.9.3-ggml-alias.patch skipped itself because
        # ggml::ggml already existed. Define the plain-name alias in this
        # parent scope so whisper takes its documented "assume ggml is added
        # by a parent CMakeLists.txt" branch and inherits ggml::ggml's
        # include dirs and link closure (ggml-base + backends).
        if(NOT TARGET ggml)
            add_library(ggml ALIAS ggml::ggml)
        endif()
    else()
        file(MAKE_DIRECTORY "${LLAMA_INSTALL}/include")
        add_library(llama STATIC IMPORTED GLOBAL)
        set_target_properties(llama PROPERTIES
            IMPORTED_LOCATION "${LLAMA_INSTALL}/lib/${CMAKE_STATIC_LIBRARY_PREFIX}llama${CMAKE_STATIC_LIBRARY_SUFFIX}"
            INTERFACE_INCLUDE_DIRECTORIES "${LLAMA_INSTALL}/include"
            MAP_IMPORTED_CONFIG_DEBUG Release
            MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
            MAP_IMPORTED_CONFIG_MINSIZEREL Release
        )
        message(STATUS "llama.cpp builds during this build - re-run cmake configure "
                       "afterwards so the full static-link closure is picked up")
    endif()

    FetchContent_Declare(
        miniaudio
        GIT_REPOSITORY https://github.com/mackron/miniaudio.git
        GIT_TAG        0.11.25
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(miniaudio)
    if(NOT TARGET miniaudio)
        add_library(miniaudio INTERFACE)
        target_include_directories(miniaudio INTERFACE "${miniaudio_SOURCE_DIR}")
    endif()

    set(BUILD_SHARED_LIBS      OFF CACHE BOOL "" FORCE)
    set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(WHISPER_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
    set(WHISPER_BUILD_SERVER   OFF CACHE BOOL "" FORCE)
    if(LLAMA_READY)
        set(WHISPER_USE_SYSTEM_GGML ON CACHE BOOL "" FORCE)
    else()
        set(WHISPER_USE_SYSTEM_GGML OFF CACHE BOOL "" FORCE)
    endif()

    FetchContent_Declare(
        whisper
        GIT_REPOSITORY https://github.com/ggml-org/whisper.cpp.git
        GIT_TAG        v1.9.3
        GIT_SHALLOW    TRUE
        PATCH_COMMAND ${CMAKE_COMMAND} -DPATCH_FILE=${CMAKE_CURRENT_SOURCE_DIR}/patches/whisper-v1.9.3-ggml-alias.patch
                      -P ${CMAKE_CURRENT_SOURCE_DIR}/patches/apply_vendor_patch.cmake
    )
    FetchContent_MakeAvailable(whisper)

    # Issue #42: the gRPC inference client (src/stt/GrpcInferenceProvider.*)
    # and its FetchContent/stub-generation/lwf_proto wiring were removed. The
    # client was compiled but never constructed anywhere, used insecure
    # credentials, exceeded gRPC's 4 MB default receive limit on long
    # dictation clips, and collapsed every failure into "gRPC failed".
    # proto/inference.proto and server/ stay as the wire contract for a
    # future TLS-based remote engine (use_remote/remote_endpoint stay
    # reserved config keys).

    target_sources(local-wisper-flow PRIVATE
        src/audio/miniaudio_impl.cpp
        src/audio/MiniaudioCapture.cpp
        # W08-1 (post-fix review 2026-12-21): TonePlayer was compiled by no
        # target at HEAD (dead source) while sound_enabled/sound_volume
        # stayed advertised - the Linux daemon now wires tone feedback
        # through the same miniaudio stack (the playback device side).
        # The light build stays without it: src/main.cpp gates the include
        # and the wiring behind LWF_BUILD_FULL, the same pattern as the
        # whisper/llama providers.
        src/audio/TonePlayer.cpp
        src/stt/LocalWhisperProvider.cpp
        src/llm/LocalLlamaProvider.cpp
    )
    add_dependencies(local-wisper-flow llama_ext)
    target_link_libraries(local-wisper-flow PRIVATE miniaudio whisper llama)
    # The engine wiring in src/main.cpp and src/cli/Mains.cpp is compiled
    # behind `#ifdef LWF_BUILD_FULL` (local whisper/llama providers, real
    # audio capture, doctor's build_has_engine). Without this definition a
    # full link still produced a binary whose daemon honestly reported
    # "no speech engine in this build (E-01)" - sources in, registration out.
    target_compile_definitions(local-wisper-flow PRIVATE LWF_BUILD_FULL=1)

    if(WIN32)
        target_sources(local-wisper-flow PRIVATE
            src/os/ActiveWindow.cpp
            src/os/DataDir.cpp
            src/os/FileDialogs.cpp
            src/os/SingleInstance.cpp
            src/os/WindowsDownloader.cpp
            src/os/WindowsHotkeyListener.cpp
            src/os/WindowsTextInjector.cpp
            src/os/WindowStyles.cpp
            src/os/WindowsTray.cpp
            # G3 (zig type-check, 2026-12-19): src/main.cpp includes and
            # instantiates WindowsHttpClient under _WIN32 (cloud STT HTTP
            # transport), but this file was never listed => the Windows
            # build failed to link with undefined references. Wired here.
            src/stt/cloud/WindowsHttpClient.cpp
        )
        # R24-1 / KINK-10 (review 2026-12-21): the GUI frontend sources,
        # gated behind `WIN32 AND LWF_GUI` (this block already sits inside
        # if(WIN32)) until the KINK-10 revival - the pages reference store
        # APIs the Linux port removed from core. LWF_GUI=ON re-adds them
        # together with the glfw/imgui/OpenGL deps below.
        if(LWF_GUI)
            target_sources(local-wisper-flow PRIVATE
                # KINK-10 (2026-12-28): the pages' core subjects - D-9 orphan
                # subjects (compiled into lwf_tests there); the GUI pages are
                # their only app-side consumers, so they ride the LWF_GUI
                # registration here (InsightsPage -> InsightsModel,
                # TransformsPage -> TransformStore + TextDiff).
                src/audio/CaptureDevices.cpp
                src/core/InsightsModel.cpp
                src/core/TextDiff.cpp
                src/core/TransformStore.cpp
                src/ui/MainWindow.cpp
                src/ui/Overlay.cpp
                src/ui/pages/DictionaryPage.cpp
                src/ui/pages/InsightsPage.cpp
                src/ui/pages/TransformsPage.cpp
                src/ui/pages/SnippetsPage.cpp
                src/ui/pages/HistoryPage.cpp
                src/ui/pages/ProfilesPage.cpp
                src/ui/theme/ThemePalette.cpp
                src/ui/widgets/Buttons.cpp
                src/ui/widgets/Display.cpp
                src/ui/widgets/Overlays.cpp
            )
        endif()
        # D-6 (R24-8, review 2026-12-21): the manifest's assembly version is
        # templated from project(VERSION) - the single version source
        # (docs/RELEASE.md) - instead of a hand-synced 0.1.0.0 literal.
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/source/app.manifest.in"
                       "${CMAKE_CURRENT_BINARY_DIR}/app.manifest" @ONLY)
        target_sources(local-wisper-flow PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app.manifest")
        # Exe icon + VERSIONINFO (followups-6): Explorer uses the first icon
        # resource for the exe tile; the tray and the window/taskbar (via
        # WindowStyles::ApplyAppIcon -> WM_SETICON) load resource id 1.
        enable_language(RC)
        target_sources(local-wisper-flow PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/LocalWisperFlow.rc")
        # Followups-4: GUI subsystem (no console window on double-click).
        # CMake maps WIN32_EXECUTABLE to -mwindows on MinGW, and the mingw-w64
        # runtime provides the WinMain stub that forwards to main(), so the
        # plain main() keeps working. LWF_CONSOLE=ON restores the console for
        # debug builds (-mconsole, i.e. the previous behaviour).
        if(NOT LWF_CONSOLE)
            set_target_properties(local-wisper-flow PROPERTIES WIN32_EXECUTABLE TRUE)
            # KINK-10 revival (MSVC): /SUBSYSTEM:WINDOWS defaults the entry
            # to WinMainCRTStartup, which demands WinMain - the mingw-w64
            # runtime's stub forwards WinMain to main() for free (the
            # historical MinGW-only shape above), but MSVC needs the explicit
            # mainCRTStartup entry to keep the plain main() working (the
            # windows-gu CI leg's first link failed on exactly this symbol).
            if(MSVC)
                target_link_options(local-wisper-flow PRIVATE "/ENTRY:mainCRTStartup")
            endif()
        endif()
        # Followups-4 ("share the exe, must work on other PCs"): statically
        # link the GCC runtime. A dynamically linked MinGW C++ exe needs
        # libstdc++-6.dll / libgcc_s_seh-1.dll (libwinpthread-1.dll for
        # std::thread) next to it - none of which exist on a clean machine,
        # which is the classic "works here, not there" failure. With -static
        # the import table drops to system DLLs only (KERNEL32, msvcrt,
        # USER32, ...). scripts/package_windows.ps1 audits this and fails the
        # package if a foreign DLL reappears.
        if(NOT MSVC)
            target_link_options(local-wisper-flow PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        target_link_libraries(local-wisper-flow PRIVATE user32 wtsapi32 winhttp bcrypt shell32 advapi32 dwmapi)

        # R24-1 / KINK-10: glfw/imgui/OpenGL are GUI-frontend-only deps -
        # fetch and link them only when LWF_GUI=ON (see the option comment
        # at the top of this file).
        if(LWF_GUI)
            find_package(OpenGL REQUIRED)

            set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
            set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
            set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
            set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)

            FetchContent_Declare(
                glfw
                GIT_REPOSITORY https://github.com/glfw/glfw.git
                GIT_TAG        3.4
                GIT_SHALLOW    TRUE
            )
            FetchContent_MakeAvailable(glfw)

            FetchContent_Declare(
                imgui
                GIT_REPOSITORY https://github.com/ocornut/imgui.git
                GIT_TAG        v1.92.9b
                GIT_SHALLOW    TRUE
            )
            FetchContent_GetProperties(imgui)
            if(NOT imgui_POPULATED)
                FetchContent_Populate(imgui)
                add_library(imgui STATIC
                    "${imgui_SOURCE_DIR}/imgui.cpp"
                    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
                    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
                    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
                    "${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp"
                    "${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp"
                )
                target_include_directories(imgui PUBLIC
                    "${imgui_SOURCE_DIR}"
                    "${imgui_SOURCE_DIR}/backends"
                )
                target_link_libraries(imgui PUBLIC glfw)
            endif()

            target_link_libraries(local-wisper-flow PRIVATE imgui OpenGL::GL)
        endif()
    endif()

    set(ONNXRUNTIME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime" CACHE PATH
        "Path to an extracted ONNX Runtime C++ distribution (must contain include/ and lib/)")
    option(LWF_REQUIRE_VAD
        "Fail configuration unless ONNX Runtime and the pinned Silero VAD model are available"
        OFF)
    set(LWF_SILERO_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/models/silero_vad.onnx")

    if(LWF_REQUIRE_VAD)
        if(NOT EXISTS "${ONNXRUNTIME_DIR}/include/onnxruntime_cxx_api.h")
            message(FATAL_ERROR
                "LWF_REQUIRE_VAD=ON but ONNX Runtime is missing under '${ONNXRUNTIME_DIR}'. "
                "Run scripts/install_ubuntu_deps.sh first.")
        endif()
        if(NOT EXISTS "${ONNXRUNTIME_DIR}/lib/libonnxruntime.so")
            message(FATAL_ERROR
                "LWF_REQUIRE_VAD=ON but libonnxruntime.so is missing under '${ONNXRUNTIME_DIR}/lib'.")
        endif()
        if(NOT EXISTS "${LWF_SILERO_MODEL}")
            message(FATAL_ERROR
                "LWF_REQUIRE_VAD=ON but models/silero_vad.onnx is missing. "
                "Run scripts/install_ubuntu_deps.sh with LWF_HOME set to the repository root.")
        endif()
    endif()

    if(EXISTS "${ONNXRUNTIME_DIR}/include/onnxruntime_cxx_api.h")
        add_library(onnxruntime SHARED IMPORTED)
        target_include_directories(onnxruntime INTERFACE "${ONNXRUNTIME_DIR}/include")
        if(WIN32)
            set_target_properties(onnxruntime PROPERTIES
                IMPORTED_IMPLIB "${ONNXRUNTIME_DIR}/lib/onnxruntime.lib"
                IMPORTED_LOCATION "${ONNXRUNTIME_DIR}/lib/onnxruntime.dll"
            )
        else()
            set_target_properties(onnxruntime PROPERTIES
                IMPORTED_LOCATION "${ONNXRUNTIME_DIR}/lib/libonnxruntime.so"
            )
        endif()

        # The app consumes the VAD provider too (silence gating), not just
        # the self-test target; wire the source, include path and define.
        if(TARGET local-wisper-flow)
            target_sources(local-wisper-flow PRIVATE src/vad/SileroVadProvider.cpp)
            target_compile_definitions(local-wisper-flow PRIVATE LWF_HAVE_VAD)
            target_link_libraries(local-wisper-flow PRIVATE onnxruntime)
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
                # The packaged ONNX runtime sits beside the executable in
                # /usr/lib/local-wisper-flow; $ORIGIN keeps it relocatable.
                set_target_properties(local-wisper-flow PROPERTIES
                    BUILD_RPATH "${ONNXRUNTIME_DIR}/lib"
                    INSTALL_RPATH "$ORIGIN")
            endif()
        endif()

        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # Keep both the linker-name symlink and its versioned SONAME target.
            file(GLOB _LWF_ONNXRUNTIME_LIBS
                CONFIGURE_DEPENDS "${ONNXRUNTIME_DIR}/lib/libonnxruntime.so*")
            if(LWF_REQUIRE_VAD AND NOT _LWF_ONNXRUNTIME_LIBS)
                message(FATAL_ERROR "ONNX Runtime shared library files were not found.")
            endif()
        endif()

        add_executable(vad-selftest
            tests/vad_selftest.cpp
            src/vad/SileroVadProvider.cpp
        )
        target_include_directories(vad-selftest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_link_libraries(vad-selftest PRIVATE lwf_core onnxruntime)
        lwf_enable_warnings(vad-selftest)
        if(WIN32)
            add_custom_command(TARGET vad-selftest POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${ONNXRUNTIME_DIR}/lib/onnxruntime.dll"
                    $<TARGET_FILE_DIR:vad-selftest>
            )
        else()
            set_target_properties(vad-selftest PROPERTIES BUILD_RPATH "${ONNXRUNTIME_DIR}/lib")
        endif()

        # UP-N8 (P1-15 follow-up): run the VAD self-test under ctest whenever
        # the target is built. add_test lives in the same conditional so a
        # light build (no ONNX Runtime, no LWF_BUILD_FULL) has no
        # vad-selftest entry at all - absent from ctest, never failing. The
        # self-test takes optional model/speech-sample args; the defaults
        # (models/silero_vad.onnx, models/jfk.wav) resolve relative to the
        # source root, and a missing data file exits 77, which ctest reports
        # as "Not Run" via SKIP_RETURN_CODE instead of a failure.
        add_test(NAME vad-selftest COMMAND vad-selftest
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(vad-selftest PROPERTIES SKIP_RETURN_CODE 77)
    else()
        message(STATUS "ONNX Runtime not found under '${ONNXRUNTIME_DIR}' - VAD provider and "
                       "vad-selftest skipped (see README section 'ONNX Runtime setup')")
    endif()
endif()

# --- .deb packaging (P2-8, FR-01, D-1: full build) --------------------------
# Layout decision: the binary lives in a private lib dir (/usr/lib/
# local-wisper-flow) next to the packaged defaults (config.json, models.json,
# transforms.json) so GetExeDir() - the app's only asset-lookup rule - finds
# them; /usr/bin/local-wisper-flow is a tiny exec wrapper. The only
# maintainer script is packaging/debian/postinst (issue #78): a best-effort,
# never-failing restart of a user daemon that is already running after an
# upgrade - it runs systemctl as root towards user managers that already
# run and nothing else. The user unit is merely INSTALLED (activation is
# `local-wisper-flow autostart enable`, a user-level systemctl call), and
# the desktop entry is a plain file (FR-01, amended by issue #78). Build
# the package from a FULL tree: cmake -DLWF_BUILD_
# FULL=ON ... && cpack -G DEB (D-1: the package ships the speech engine).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # All our install rules carry COMPONENT lwf and the CPack config below
    # installs ONLY that component: the FetchContent'd subprojects (the
    # grpc/protobuf/c-ares set that shipped before issue #42 removed the
    # gRPC client, whisper.cpp, nlohmann/json) register their own install()
    # rules (headers, cmake package configs, even their CLI tools) under the
    # default "Unspecified" component, which a plain `cpack -G DEB` would
    # happily sweep into the package (found building the release .deb from
    # the full tree, 2026-12-19: 486 leaked files incl. /usr/bin/adig).
    install(TARGETS local-wisper-flow
            RUNTIME DESTINATION lib/local-wisper-flow
            COMPONENT lwf)
    # R24-6 (review 2026-12-21, waiver D-5): transforms.json stays installed
    # although the transform feature wiring is deferred - dead weight
    # accepted until D-5 lands.
    install(FILES packaging/config.json models.json transforms.json
            DESTINATION lib/local-wisper-flow
            COMPONENT lwf)
    install(PROGRAMS packaging/local-wisper-flow.sh
            RENAME local-wisper-flow
            DESTINATION bin
            COMPONENT lwf)
    install(PROGRAMS packaging/local-wisper-flow.sh
            RENAME lwf
            DESTINATION bin
            COMPONENT lwf)
    install(FILES packaging/localwisperflow.service
            DESTINATION lib/systemd/user
            COMPONENT lwf)
    install(FILES packaging/local-wisper-flow.desktop
            DESTINATION share/applications
            COMPONENT lwf)
    # R27-4 companion (review 2026-12-21): the hicolor icon backs the
    # .desktop entry above (Icon=local-wisper-flow) - without it the
    # launcher tile falls back to the generic gear.
    install(FILES packaging/local-wisper-flow.png
            DESTINATION share/icons/hicolor/48x48/apps
            COMPONENT lwf)
    # The pinned VAD model is shipped next to the daemon executable. At
    # runtime the daemon prefers a per-user copy and falls back to this
    # read-only packaged copy.
    if(EXISTS "${LWF_SILERO_MODEL}")
        install(FILES "${LWF_SILERO_MODEL}"
                DESTINATION lib/local-wisper-flow
                COMPONENT lwf)
    elseif(LWF_REQUIRE_VAD)
        message(FATAL_ERROR "Cannot package VAD: models/silero_vad.onnx is missing.")
    endif()
    if(_LWF_ONNXRUNTIME_LIBS)
        install(FILES ${_LWF_ONNXRUNTIME_LIBS}
                DESTINATION lib/local-wisper-flow
                COMPONENT lwf)
    elseif(LWF_REQUIRE_VAD)
        message(FATAL_ERROR "Cannot package VAD: libonnxruntime.so files are missing.")
    endif()
    # Issue #77 (2026-12-28): NOTICE.md carries the third-party
    # attribution table (whisper.cpp, llama.cpp, miniaudio, imgui, glfw,
    # nlohmann/json, ONNX Runtime - version, license, source for each)
    # and the binary statically includes that code, so the package must
    # ship it alongside LICENSE; the license texts themselves are
    # referenced from NOTICE.md (MIT/Apache-2.0/BSD-3-Clause/zlib, all
    # standard, no local copies needed).
    install(FILES README.md PRIVACY.md SECURITY.md LICENSE NOTICE.md
                  docs/UBUNTU_DEPS.md docs/UBUNTU_TEST_MATRIX.md
            DESTINATION share/doc/local-wisper-flow
            COMPONENT lwf)

    set(CPACK_PACKAGE_NAME "local-wisper-flow")
    set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
    # Canonical Debian filename: local-wisper-flow_0.1.0_amd64.deb on x86_64,
    # local-wisper-flow_0.1.0_arm64.deb on aarch64 (CPack would otherwise
    # append -Linux). Issue #89: the architecture follows the BUILD target
    # (CMAKE_SYSTEM_PROCESSOR) through cmake/DebianPackageArch.cmake, which
    # fails the configure on any other architecture instead of packaging a
    # mislabelled .deb.
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/DebianPackageArch.cmake")
    lwf_debian_package_arch(LWF_DEBIAN_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
    set(CPACK_SYSTEM_NAME "${LWF_DEBIAN_ARCH}")
    set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}_${PROJECT_VERSION}_${LWF_DEBIAN_ARCH}")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "Local-first voice dictation for Ubuntu 24.04 - hold a key, speak, release")
    set(CPACK_PACKAGE_DESCRIPTION
        "Offline-by-default dictation daemon: press-to-talk capture, local whisper transcription, text injection into the focused app, a settings TUI and doctor/status/report CLI. Speech models download only on explicit consent with sha256 verification.")
    set(CPACK_PACKAGE_CONTACT "Local WisperFlow project")
    set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/devansh1012007/Local-Wisper-Flow")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Local WisperFlow project")
    set(CPACK_DEBIAN_PACKAGE_SECTION "sound")
    set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "${LWF_DEBIAN_ARCH}")
    # Runtime deps, issue #76 (2026-12-28): the shipped binary links
    # libcurl, libncurses/libtinfo, libX11 and libXtst - those entries are
    # now AUTO-DERIVED by dpkg-shlibdeps from the actual binary (exact
    # versions, and libstdc++6/libc6 floors come along automatically; the
    # old manual list omitted libx11, libxtst, libstdc++ and a libc
    # version entirely). CPackDeb APPENDS the auto-derived list to this
    # manual list (Modules/Internal/CPack/CPackDeb.cmake: AUTO_DEPENDS is
    # list(APPEND)ed), so this list keeps ONLY what shlibdeps cannot see:
    # runtime TOOLS, not shared libraries. If dpkg-shlibdeps is absent at
    # package time CPackDeb degrades gracefully to this list alone
    # (a message, not an error).
    set(CPACK_DEBIAN_PACKAGE_DEPENDS
        "libnotify-bin | notification-daemon, xclip, wl-clipboard")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    # Issues #58/#59: the bundled ONNX Runtime is a private library that
    # ships beside the daemon behind a $ORIGIN RUNPATH. Point
    # dpkg-shlibdeps at its build-tree directory (CPackDeb passes it as
    # -l<dir>) so the daemon's libonnxruntime.so reference resolves to the
    # packaged copy rather than to an unknown system package.
    if(ONNXRUNTIME_DIR)
        set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS_PRIVATE_DIRS "${ONNXRUNTIME_DIR}/lib")
    endif()
    set(CPACK_GENERATOR "DEB")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    # Install ONLY our lwf component (see the COMPONENT note above): keeps
    # the FetchContent subprojects' install rules out of the package.
    set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};${CMAKE_PROJECT_NAME};lwf;/")
    # Issue #78: ship packaging/debian/postinst (best-effort restart of a
    # running user daemon on upgrade; never fails the install). Must precede
    # include(CPack), which snapshots the CPACK_* variables.
    set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/debian/postinst")
    include(CPack)
endif()
