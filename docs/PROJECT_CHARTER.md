# WisperFlow Launchpad

**Project type:** Product development and release-readiness initiative  
**Product:** Local WisperFlow  
**Primary objective:** Make private, dependable voice input a first-class way to write on desktop.

## Product promise

Hold a configured hotkey, speak naturally, and insert a transcript into the application that already has focus. Local Whisper transcription is the default path. Optional cleanup can run locally, while cloud speech services remain opt-in and require explicit consent.

The product should remain useful without an account, telemetry pipeline, or mandatory cloud dependency.

## Current baseline

This charter describes the state recorded in the repository on 2026-12-23.

- **Ubuntu 24.04 amd64:** the current production distribution target. The release workflow publishes a `.deb` and SHA-256 checksums.
- **Linux desktop:** a daemon, CLI, and settings TUI are available. On Wayland, the documented default trigger path is a desktop shortcut invoking the CLI; hold-to-talk requires the opt-in evdev path.
- **Windows:** the portable core is built and tested in CI. The redesigned web GUI is browser-tested, but its native WebView2 host and end-user Windows packaging are not currently published.
- **Speech providers:** local Whisper is the default. Cloud STT is an explicit opt-in path; provider contracts still require live verification against real provider accounts before being described as production-verified.

For authoritative installation and release details, see [DEPLOYMENT.md](../DEPLOYMENT.md), [the release guide](RELEASE.md), and [the Windows manual test checklist](MANUAL_TEST_WINDOWS.md).

## Product principles

1. **Local by default.** Audio and transcripts stay on the device unless a user explicitly selects a network-backed provider.
2. **Consent is a real boundary.** Cloud features must be disabled by default, clearly described, and gated before data leaves the machine.
3. **Insertion is the product.** Recognition quality matters, but so do hotkeys, cancellation, focus handling, paste behavior, and recovery.
4. **Honest platform support.** CI coverage, a browser demo, a compiled core, and a shippable desktop application are different claims.
5. **Predictable failure.** Microphone loss, missing models, provider errors, and cancellation must fail safely and explain what happened.
6. **Maintainable engineering.** Changes need focused tests, documented trade-offs, reproducible builds, and reviewable pull requests.

## Workstreams

### 1. Release truth and onboarding

Keep installation instructions aligned with actual release artifacts. Make first-run setup, model downloads, checksum validation, microphone checks, and diagnostics understandable to a new user.

**Exit criteria:** a clean machine can install the supported package, complete setup, run local dictation, and recover from common setup failures using documented steps.

### 2. Windows desktop integration

Complete the native host integration for the redesigned GUI, then restore a real Windows application build and packaging pipeline. Do not advertise a Windows release until the integrated application is built, tested, and packaged in CI.

**Exit criteria:** the application launches on a clean supported Windows machine; hotkey capture, audio capture, transcription, text injection, settings persistence, cancellation, and uninstall/upgrade paths pass automated and manual checks.

### 3. Linux desktop reliability

Keep the Ubuntu 24.04 production path stable. Improve session integration and document the differences between X11, Wayland shortcut triggering, and the opt-in evdev backend without hiding permission requirements.

**Exit criteria:** the supported Ubuntu path has reproducible installation, daemon lifecycle, hotkey/trigger behavior, TUI configuration, and diagnostics.

### 4. Speech quality and writing workflow

Improve language handling, streaming segmentation, vocabulary correction, snippets, optional cleanup, and per-application behavior without making the core dictation path dependent on a remote service.

**Exit criteria:** user-visible behavior is covered by tests and representative local evaluations; regressions in latency, text integrity, or cancellation are detectable.

### 5. Privacy, security, and supply chain

Keep network access allowlisted, secrets environment-only, logs redacted, model downloads pinned and hash-checked, and release artifacts verifiable. Treat any new telemetry or remote processing as a product and consent decision, not an implementation shortcut.

**Exit criteria:** CI privacy gates remain green, model provenance is reviewable, release checksums are published, and security documentation matches runtime behavior.

## Prioritization

Use this order when work competes for attention:

1. Data loss, privacy boundary, security, and crash-safety defects.
2. Release blockers and broken first-run or core dictation flows.
3. Platform integration needed to make a promised platform genuinely shippable.
4. High-frequency workflow improvements that reduce friction for daily use.
5. Cosmetic work and speculative integrations.

The repository's detailed engineering ledger remains in [docs/PROGRESS.md](PROGRESS.md). This charter is the product-facing summary, not a replacement for implementation evidence or open technical decisions.

## Definition of done

A change is not complete because it compiles once. A user-facing change is done when:

- behavior and platform scope are described accurately;
- relevant unit, integration, and regression tests pass;
- the repository's required CI checks pass;
- privacy, network, permissions, and data-retention effects are reviewed;
- install, upgrade, recovery, and accessibility implications are documented where relevant;
- the change is reviewed through a focused pull request.

## Explicit non-goals

- Making cloud transcription mandatory.
- Uploading raw microphone recordings or transcripts for analytics.
- Claiming support for operating systems that have not passed the release gates.
- Shipping model weights without validating their licenses and provenance.
