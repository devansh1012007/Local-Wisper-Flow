#include "core/SettingsStore.h"
#include "core/AtomicFile.h"
#include "core/Log.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

#ifndef _WIN32
// P1-9 (audit M5): config.json (and its .bak/.tmp) is user-private.
#include <sys/stat.h>
#endif

namespace {

const std::vector<SettingsStore::SchemaEntry>& BuildSchema() {
    // hot_apply semantics (kink 3 / P1-5 follow-up, 2026-12-19): true = the
    // Linux daemon's SIGHUP reload applies the key live (the main.cpp reload
    // block + UpdateBindings, P1-8); false = restart required. This is the
    // single source of truth for the TUI's [applies now]/[restart] labels
    // and MarkSaved's restart list (SettingsMenuModel reads the schema
    // directly; the hand-mirrored kLinuxLiveKeys list is gone). ClassifyDiff
    // (SettingsUiModel) uses the same flag; the Windows GUI's ApplySettings
    // rebuild (main.cpp) pushes its live keys through the same setters.
    // Linux SIGHUP also updates history_enabled, preroll_enabled and
    // preroll_ms: history writes are gated immediately, and SetSettings
    // rebuilds the pre-roll ring so disabling it stops between-session
    // microphone capture. The Linux reload likewise pushes
    // clipboard_restore_delay_ms into the running injector
    // (SetClipboardRestoreDelayMs).
    static const std::vector<SettingsStore::SchemaEntry> schema = {
        {"schema_version", SettingsStore::Type::Int, 1, "", 1, 1, false},
        {"hotkey_code", SettingsStore::Type::Int, 165, "", 0, 255, false},
        // Linux-only companion to hotkey_code: an X11 keysym for a single-key
        // push-to-talk hotkey (0 = unmapped; the hotkey_ptt chord is primary).
        // hotkey_code keeps Windows VK semantics and is not honored on Linux.
        {"hotkey_keysym", SettingsStore::Type::Int, 0, "", 0, 2147483647, true},
        {"hotkey_ptt", SettingsStore::Type::String, 0, "", 0, 0, true},
        {"hotkey_handsfree", SettingsStore::Type::String, 0, "", 0, 0, true},
        {"hotkey_cancel", SettingsStore::Type::String, 0, "Escape", 0, 0, true},
        {"hotkey_command", SettingsStore::Type::String, 0, "", 0, 0, true},
        {"hotkey_paste_last", SettingsStore::Type::String, 0, "", 0, 0, true},
        {"double_tap_handsfree", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        {"double_tap_window_ms", SettingsStore::Type::Int, 400, "", 100, 2000, false},
        {"min_hold_ms", SettingsStore::Type::Int, 250, "", 50, 5000, false},
        {"max_recording_ms", SettingsStore::Type::Int, 30000, "", 1000, 120000, false},
        {"hands_free_silence_ms", SettingsStore::Type::Int, 1500, "", 0, 10000, false},
        // Issue #25: milliseconds the mic stays hot after a push-to-talk
        // release before the engine stops the capture and transcribes, so
        // in-flight frames and the utterance tail land in the recording
        // instead of clipping the last syllable (0 = immediate stop, the
        // pre-fix behavior). A second press inside the tail window is consumed
        // by the ongoing session (HandlePress only starts from IDLE) - no
        // double-start. hot_apply false: the Linux daemon's SIGHUP reload
        // pushes the startup snapshot without refreshing this field, so a
        // restart is required - same restart-only class as min_hold_ms. The
        // Windows GUI applies it live through its own ApplySettings ->
        // SetSettings rebuild.
        {"release_hangover_ms", SettingsStore::Type::Int, 200, "", 0, 500, false},
        // Issue #47: opt-in pre-roll buffer - when on, the engine keeps the
        // capture device open BETWEEN dictations and prepends the last
        // preroll_ms of pre-press audio to the next session's STT input.
        // Off by default; the mic-stays-open indicator rides the engine's
        // status line. hot_apply true: SIGHUP calls SetSettings, which
        // rebuilds the bounded ring and closes rolling capture when disabled.
        {"preroll_enabled", SettingsStore::Type::Bool, 0, "", 0, 0, true},
        // Issue #47: the pre-roll window in milliseconds (350 default; 0..1000).
        // 0 disables the ring and between-session capture even when
        // preroll_enabled is true. Pre-roll audio stays in memory, is never
        // written to disk and is never VAD-scored. hot_apply true: SIGHUP
        // applies the new window via SetSettings and rebuilds the ring.
        {"preroll_ms", SettingsStore::Type::Int, 350, "", 0, 1000, true},
        {"avoid_altgr_conflict", SettingsStore::Type::Bool, 1, "", 0, 0, false},
        {"whisper_model_path", SettingsStore::Type::String, 0, "ggml-base.en.bin", 0, 0, false},
        {"whisper_language", SettingsStore::Type::String, 0, "auto", 0, 0, false},
        // Issue #49: vad_threshold is hot-applied live now - the daemon's
        // SIGHUP reload block pushes the reloaded value into the running
        // engine (DictationEngine::SetVadThreshold -> IVadProvider::
        // SetThreshold), which is what makes the one-click calibration's
        // write apply without a restart. hot_apply stays false for the
        // provider-less keys (model paths) that truly rebuild at startup.
        {"vad_threshold", SettingsStore::Type::Double, 0.6, "", 0.0, 1.0, true},
        {"llm_model_path", SettingsStore::Type::String, 0, "", 0, 0, false},
        {"cleanup_enabled", SettingsStore::Type::Bool, 1, "", 0, 0, true},
        {"cleanup_min_words", SettingsStore::Type::Int, 4, "", 1, 100, false},
        {"cleanup_timeout_ms", SettingsStore::Type::Int, 2000, "", 200, 30000, false},
        {"cleanup_language_policy", SettingsStore::Type::String, 0, "keep", 0, 0, false},
        {"spoken_commands_aggressive", SettingsStore::Type::Bool, 0, "", 0, 0, true},
        {"dictionary_fuzzy", SettingsStore::Type::Bool, 1, "", 0, 0, false},
        {"snippet_mode", SettingsStore::Type::String, 0, "whole", 0, 0, true},
        {"command_timeout_ms", SettingsStore::Type::Int, 8000, "", 500, 60000, false},
        {"use_remote", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        {"remote_endpoint", SettingsStore::Type::String, 0, "localhost:50051", 0, 0, false},
        {"inject_delay_ms", SettingsStore::Type::Int, 0, "", 0, 500, true},
        // Linux clipboard paste restore window; long enough for a busy target app to request clipboard data.
        {"clipboard_restore_delay_ms", SettingsStore::Type::Int, 1500, "", 250, 10000, true},
        {"streaming_stt", SettingsStore::Type::Bool, 1, "", 0, 0, false},
        {"streaming_min_segment_ms", SettingsStore::Type::Int, 3000, "", 1000, 30000, false},
        {"streaming_pause_ms", SettingsStore::Type::Int, 700, "", 300, 5000, false},
        {"stt_provider", SettingsStore::Type::String, 0, "local", 0, 0, false},
        {"stt_consent_accepted", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        // Issue #40: opt-out for attaching personal-dictionary terms to cloud
        // STT requests (Gnani/ElevenLabs "keyterms", Muse "keywords"). The
        // default false = the pre-#40 behavior (terms ride along) and that is
        // a documented choice: an unreadable (absent/corrupt/wrong-typed)
        // value resolves to this default, and the additive-only contract must
        // not change existing installs' request shape on upgrade - the
        // honesty half lives in the consent copy, which now names the
        // dictionary everywhere it used to claim recordings-only. hot_apply
        // is false: the cloud provider pins its term list at construction
        // (startup), so a toggle applies after restart; the payload decision
        // itself is CloudDictionaryKeyterms (core/CloudKeyterms.h). Inert on
        // the Linux daemon until a cloud provider lands there.
        {"stt_cloud_dictionary_off", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        {"stt_language", SettingsStore::Type::String, 0, "indic-auto", 0, 0, false},
        {"stt_timeout_ms", SettingsStore::Type::Int, 15000, "", 1000, 60000, false},
        {"stt_max_clips", SettingsStore::Type::Int, 40, "", 1, 200, false},
        // #48 (mic picker): hot_apply TRUE now - the Linux daemon's SIGHUP
        // reload applies a changed mic_device live on FULL builds (the
        // engine re-opens the capture before the next dictation, see
        // DictationEngine::SetMicDevice), so the TUI's [applies now] label
        // and MarkSaved's restart list tell the truth. Light builds have no
        // capture at all (the key is inert there - neither reload nor
        // restart does anything), and the E-10 null-capture degrade path
        // stays restart-only; the TUI picker only exists where
        // enumeration does, i.e. FULL builds.
        {"mic_device", SettingsStore::Type::String, 0, "", 0, 0, true},
        {"sound_enabled", SettingsStore::Type::Bool, 1, "", 0, 0, false},
        {"sound_volume", SettingsStore::Type::Double, 0.3, "", 0.0, 1.0, false},
        {"reduce_motion", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        {"mini_x", SettingsStore::Type::Int, -1, "", -1000000, 1000000, false},
        {"mini_y", SettingsStore::Type::Int, -1, "", -1000000, 1000000, false},
        // Privacy switch: append is gated by HistoryStore::SetEnabled on SIGHUP.
        {"history_enabled", SettingsStore::Type::Bool, 1, "", 0, 0, true},
        {"keep_raw_in_history", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        {"history_max_entries", SettingsStore::Type::Int, 1000, "", 10, 100000, false},
        {"history_max_age_days", SettingsStore::Type::Int, 90, "", 1, 3650, false},
        {"debug_log_transcripts", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        {"dictation_enabled", SettingsStore::Type::Bool, 1, "", 0, 0, true},
        {"first_run", SettingsStore::Type::Bool, 1, "", 0, 0, false},
        // Linux daemon flags (plan 2026-11-21, change C09): evdev hotkey is an
        // explicit opt-in because reading /dev/input needs the input group;
        // toasts can be silenced for silent-background operation.
        {"hotkey_evdev_enabled", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        {"daemon_toasts", SettingsStore::Type::Bool, 1, "", 0, 0, true},
        // Issue #84: the StatusNotifierItem tray indicator (Linux; needs
        // libdbus-1 at build time). hot_apply true: the daemon's SIGHUP
        // reload starts or stops the tray item live. Additive key (schema
        // keys are additive-only).
        {"tray_enabled", SettingsStore::Type::Bool, 1, "", 0, 0, true},
        // W02-5: this row existed in the STUDIO build (D-OP4 appended it at
        // the end of the schema) and was dropped in the ubuntu port while
        // the engine kept consuming EngineSettings.quiet_speech_boost
        // (DictationEngine's streaming-commit and tail/one-shot gain paths).
        // README's "keys are additive-only across releases" contract requires
        // it back; default false mirrors the EngineTypes default. hot_apply
        // is false (orchestrator integration, 2026-12-21): the LINUX daemon's
        // SIGHUP reload pushes the startup snapshot without refreshing this
        // field, so a restart is required (the reload scope log counts it
        // restart-only) and the schema flag must not promise "[applies now]"
        // in the TUI. The Windows GUI applies it live via its own
        // ApplySettings -> SetSettings path, which does not read this flag.
        {"quiet_speech_boost", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        // Issue #51: opt-in trim of leading/trailing silence from the
        // STT-bound audio, sliced at the recorded VAD speech span with
        // head/tail padding (less audio -> less latency and fewer
        // silence-fed hallucinations; the too-short gates and the
        // quiet-speech ratio keep running on the raw recording). Default
        // false mirrors the EngineTypes default (opt-in like the issue's
        // spirit). hot_apply false: the Linux daemon's SIGHUP reload pushes
        // the startup snapshot without refreshing this field, so a restart is
        // required - the same restart-only class as min_hold_ms /
        // release_hangover_ms. The Windows GUI applies it live through its
        // own ApplySettings -> SetSettings rebuild.
        {"silence_trim_enabled", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        // Issue #51: the head/tail padding kept around the speech span, in
        // milliseconds (default 150, clamp 0-500). Restart-only for the same
        // reason as silence_trim_enabled above.
        {"silence_trim_pad_ms", SettingsStore::Type::Int, 150, "", 0, 500, false},
        // Issue #50: opt-in local noise suppression (spectral subtraction on
        // the capture stream, before VAD and STT - src/audio/Dsp.h). Off by
        // default per the issue's "benchmarked before enabling" ask; the
        // measurements live in bench/lwf_dsp_bench.cpp + docs/BENCHMARKS.md.
        // hot_apply false: the Linux daemon's SIGHUP reload pushes the
        // startup snapshot without refreshing this field, so a restart is
        // required - same restart-only class as silence_trim_enabled; the
        // engine applies the flag per session, so the Windows GUI's
        // SetSettings path picks it up at the next dictation.
        {"noise_suppression_enabled", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        // Issue #50: suppression strength 0-100 (the overestimation factor
        // and the spectral gain floor derive from it, Dsp.h). Default and
        // clamp range are the EngineTypes defaults (ClampNoiseStrength
        // mirrors this row).
        {"noise_suppression_strength", SettingsStore::Type::Int, 60, "", 0, 100, false},
        // Issue #50: opt-in automatic gain control - slow bounded
        // amplification of quiet speech (gain in [1, 8], never attenuates,
        // silence-safe, clip-clamped). Distinct from quiet_speech_boost,
        // which normalizes the finished STT buffer post-hoc; this one acts
        // on the live capture stream, so the VAD and the null-VAD energy
        // heuristic hear the amplified audio too.
        {"agc_enabled", SettingsStore::Type::Bool, 0, "", 0, 0, false},
        // Issue #82: how the Linux daemon delivers the paste chord on a
        // Wayland session once the dictation is on the clipboard. "manual"
        // (default) is the previous behaviour - a toast asks the user to
        // press Ctrl+V - so existing installs change nothing on upgrade.
        // "portal" sends the chord through the XDG Desktop Portal
        // RemoteDesktop API (needs libdbus-1 at build time and the user's
        // approval of one portal dialog); "ydotool" runs `ydotool key`
        // (needs ydotool 1.0 or newer and its daemon). An unknown value
        // reads as manual with a logged warning (os/LinuxWaylandPaste.h).
        // hot_apply true: the daemon's SIGHUP reload pushes the value into
        // the running injector (SetWaylandPasteBackend). Inert on X11 and
        // Windows.
        {"wayland_paste_backend", SettingsStore::Type::String, 0, "manual", 0, 0, true},
    };
    return schema;
}

}

const std::vector<SettingsStore::SchemaEntry>& SettingsStore::Schema() {
    return BuildSchema();
}

SettingsStore::SettingsStore(std::string path) : path_(std::move(path)) {
    Load();
}

const SettingsStore::SchemaEntry* SettingsStore::FindSchema(const std::string& key) const {
    for (const SchemaEntry& entry : BuildSchema()) {
        if (key == entry.key) {
            return &entry;
        }
    }
    return nullptr;
}

void SettingsStore::Load() {
    bool persist_restored_backup = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        clamped_.clear();
        corrupt_ = false;
        restored_from_backup_ = false;
        LoadLocked();
        persist_restored_backup = restored_from_backup_;
        restored_from_backup_ = false;
    }
    // Save() takes mutex_ itself. Persist only after LoadLocked has released
    // it; otherwise recovery would deadlock on the normal atomic-save path.
    if (persist_restored_backup && !Save()) {
        lwf::Log::Error("config: restored backup is usable in memory but could not be "
                        "persisted as the primary config; it will be retried next startup");
    }
}

void SettingsStore::ApplyDefaultsLocked() {
    raw_unknown_.clear();
    for (const SchemaEntry& entry : BuildSchema()) {
        if (entry.type != Type::String) {
            numbers_[entry.key] = entry.default_value;
        } else {
            strings_[entry.key] = entry.default_string;
        }
        if (entry.type == Type::Bool) {
            bools_[entry.key] = entry.default_value != 0.0;
        }
    }
}

void SettingsStore::LoadLocked() {

    std::ifstream file(path_);
    if (!file.is_open()) {
        loaded_existing_ = false;
        ApplyDefaultsLocked();
        return;
    }

    nlohmann::json json;
    try {
        file >> json;
        if (!json.is_object()) {
            throw std::runtime_error("config root must be an object");
        }
        loaded_existing_ = true;
    } catch (const std::exception&) {
        corrupt_ = true;
        loaded_existing_ = false;
        file.close();
        std::error_code ec;
        std::filesystem::rename(path_, path_ + ".bad", ec);
        if (ec) {
            // R02-3: the corrupt primary could not be moved aside, so
            // retrying the load would parse it (and fail the same rename)
            // forever. Fall back to defaults in place instead.
            lwf::Log::Warning("config: could not rename corrupt '" + path_ +
                              "' to .bad: " + ec.message());
            ApplyDefaultsLocked();
            return;
        }
        // R02-6: every Save() leaves a .bak; a parseable backup beats
        // factory defaults when the primary is corrupt.
        nlohmann::json backup;
        std::ifstream backup_file(path_ + ".bak");
        bool backup_ok = false;
        if (backup_file.is_open()) {
            try {
                backup_file >> backup;
                backup_ok = backup.is_object();
            } catch (const std::exception&) {
                backup_ok = false;
            }
        }
        if (!backup_ok) {
            ApplyDefaultsLocked();
            return;
        }
        lwf::Log::Warning("config: '" + path_ +
                          "' is corrupt; restored from backup");
        json = std::move(backup);
        loaded_existing_ = true;
        restored_from_backup_ = true;
    }

    for (auto it = json.begin(); it != json.end(); ++it) {
        const SchemaEntry* entry = FindSchema(it.key());
        if (entry == nullptr) {
            continue;
        }
        switch (entry->type) {
            case Type::Int:
            case Type::Double: {
                double value = 0.0;
                if (it->is_number()) {
                    value = it->get<double>();
                } else {
                    value = entry->default_value;
                }
                if (value < entry->min_value || value > entry->max_value) {
                    value = std::clamp(value, entry->min_value, entry->max_value);
                    clamped_.push_back(it.key());
                }
                numbers_[it.key()] = value;
                if (entry->type == Type::Bool) {
                    bools_[it.key()] = value != 0.0;
                }
                break;
            }
            case Type::Bool:
                bools_[it.key()] = it->is_boolean() ? it->get<bool>() : entry->default_value != 0.0;
                numbers_[it.key()] = bools_[it.key()] ? 1.0 : 0.0;
                break;
            case Type::String:
                strings_[it.key()] = it->is_string() ? it->get<std::string>()
                                                     : std::string(entry->default_string);
                break;
        }
    }

    for (const SchemaEntry& entry : BuildSchema()) {
        if (json.find(entry.key) == json.end()) {
            if (entry.type != Type::String) {
                numbers_[entry.key] = entry.default_value;
            } else {
                strings_[entry.key] = entry.default_string;
            }
            if (entry.type == Type::Bool) {
                bools_[entry.key] = entry.default_value != 0.0;
            }
        }
    }

    raw_unknown_.clear();
    nlohmann::json unknown;
    for (auto it = json.begin(); it != json.end(); ++it) {
        if (FindSchema(it.key()) == nullptr) {
            unknown[it.key()] = *it;
        }
    }
    raw_unknown_ = unknown.dump();
}

// UP-N12 (P2-9, FR-17): Save reports whether the config actually landed
// on disk. A false return keeps the caller's unsaved-changes state set and
// lets the TUI say so instead of claiming success.
bool SettingsStore::Save() {
    std::lock_guard<std::mutex> lock(mutex_);
    nlohmann::json json;
    if (!raw_unknown_.empty()) {
        try {
            json = nlohmann::json::parse(raw_unknown_, nullptr, false);
        } catch (const std::exception&) {
            json = nlohmann::json::object();
        }
        if (!json.is_object()) {
            json = nlohmann::json::object();
        }
    }
    for (const auto& [key, value] : numbers_) {
        const SchemaEntry* entry = FindSchema(key);
        if (entry != nullptr && entry->type == Type::Int) {
            json[key] = static_cast<int>(std::llround(value));
        } else if (entry != nullptr && entry->type == Type::Bool) {
            json[key] = value != 0.0;
        } else {
            json[key] = value;
        }
    }
    for (const auto& [key, value] : strings_) {
        json[key] = value;
    }

    const std::string tmp_path = lwf::UniqueTmpPath(path_);
    {
        std::ofstream tmp(tmp_path, std::ios::trunc);
        if (!tmp.is_open()) {
            return false;
        }
#ifndef _WIN32
        ::chmod(tmp_path.c_str(), 0600);  // P1-9: survives the rename
#endif
        tmp << json.dump(4) << '\n';
        tmp.flush();
        if (!tmp) {
            std::error_code cleanup_ec;
            std::filesystem::remove(tmp_path, cleanup_ec);
            return false;
        }
    }
    // R02-5: the tmp must reach the disk before it is renamed over the
    // live config, or a crash right after the rename leaves it empty.
    if (!lwf::SyncFileToDisk(tmp_path)) {
        std::error_code cleanup_ec;
        std::filesystem::remove(tmp_path, cleanup_ec);
        return false;
    }
    std::error_code ec;
    std::filesystem::copy_file(path_, path_ + ".bak", std::filesystem::copy_options::overwrite_existing, ec);
#ifndef _WIN32
    if (!ec) {
        ::chmod((path_ + ".bak").c_str(), 0600);  // P1-9
    }
#endif
    ec.clear();
    std::filesystem::rename(tmp_path, path_, ec);
    if (ec) {
        std::error_code cleanup_ec;
        std::filesystem::remove(tmp_path, cleanup_ec);
        return false;
    }
    (void)lwf::SyncParentDirectory(path_);
    return true;
}

double SettingsStore::GetNumber(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = numbers_.find(key);
    return it != numbers_.end() ? it->second : 0.0;
}

int SettingsStore::GetInt(const std::string& key) const {
    return static_cast<int>(std::llround(GetDouble(key)));
}

double SettingsStore::GetDouble(const std::string& key) const {
    return GetNumber(key);
}

bool SettingsStore::GetBool(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = bools_.find(key);
    return it != bools_.end() ? it->second : false;
}

std::string SettingsStore::GetString(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = strings_.find(key);
    return it != strings_.end() ? it->second : std::string();
}

void SettingsStore::SetNumber(const std::string& key, double value) {
    const SchemaEntry* entry = FindSchema(key);
    if (entry == nullptr) {
        return;
    }
    if (entry->type != Type::Bool &&
        (value < entry->min_value || value > entry->max_value)) {
        value = std::clamp(value, entry->min_value, entry->max_value);
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        numbers_[key] = value;
        if (entry->type == Type::Bool) {
            bools_[key] = value != 0.0;
        }
    }
    Notify(key);
}

void SettingsStore::SetInt(const std::string& key, int value) {
    SetNumber(key, static_cast<double>(value));
}

void SettingsStore::SetDouble(const std::string& key, double value) {
    SetNumber(key, value);
}

void SettingsStore::SetBool(const std::string& key, bool value) {
    SetNumber(key, value ? 1.0 : 0.0);
}

void SettingsStore::SetString(const std::string& key, const std::string& value) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        strings_[key] = value;
    }
    Notify(key);
}

bool SettingsStore::HasKey(const std::string& key) const {
    const SchemaEntry* entry = FindSchema(key);
    if (entry == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return entry->type == Type::String ? strings_.count(key) > 0 : numbers_.count(key) > 0;
}

bool SettingsStore::IsHotApply(const std::string& key) const {
    const SchemaEntry* entry = FindSchema(key);
    return entry != nullptr && entry->hot_apply;
}

std::vector<std::string> SettingsStore::ClampedOnLastLoad() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return clamped_;
}

bool SettingsStore::CorruptOnLastLoad() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return corrupt_;
}

bool SettingsStore::LoadedExistingFile() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return loaded_existing_;
}

void SettingsStore::AddListener(const std::string& key, Listener listener) {
    std::lock_guard<std::mutex> lock(mutex_);
    listeners_[key].push_back(std::move(listener));
}

void SettingsStore::Notify(const std::string& key) {
    std::vector<Listener> to_call;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = listeners_.find(key);
        if (it != listeners_.end()) {
            to_call = it->second;
        }
    }
    for (Listener& listener : to_call) {
        listener(key);
    }
}
