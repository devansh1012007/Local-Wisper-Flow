#pragma once

#include <cstddef>
#include <string>
#include <vector>

// Issue #40 (dictionary consent): a cloud STT request carries more than the
// recording. Every cloud provider attaches the personal dictionary's words as
// recognition hints - Gnani and ElevenLabs send repeated "keyterms" multipart
// fields, Muse a "keywords" JSON array - so names and internal terms leave the
// machine together with the audio. This seam decides that attachment from the
// additive opt-out key so the decision is unit-testable without a provider or
// a transport (same shape as ConsentGate: pure, no I/O, and it never logs or
// otherwise inspects the words' contents).

// Additive schema key (SettingsStore BuildSchema row of the same name). The
// default is false = the pre-#40 behavior, where dictionary words ARE attached
// to cloud requests. That default is a documented choice, not an oversight: an
// absent, corrupt, or wrong-typed value resolves to the schema default, and
// the additive-only settings contract requires an upgrade not to change the
// request shape existing installs already send. The honesty half of the fix
// lives in the consent copy (README "Cloud speech-to-text", the GUI Cloud
// pages), which names the dictionary instead of claiming recordings-only.
constexpr const char* kSttCloudDictionaryOffKey = "stt_cloud_dictionary_off";

// Term bound for the payload handed to providers. It mirrors the per-request
// term cap the cloud request builders already enforce at every vendor -
// GnaniContract.h kKeytermsCap, ElevenLabsContract.h kKeytermsCap, and
// MuseContract.h kKeywordsCap (200 each today) - keeping the payload finite
// before the per-term filters run, so a future cap change in any of those
// three contracts is traceable to this mirror. The bound is a number only -
// vendor field and endpoint names stay confined to src/stt/cloud/
// (scripts/check_hygiene.sh).
constexpr std::size_t kCloudKeytermsCap = 200;

// The dictionary words that may ride along on cloud STT requests: the first
// kCloudKeytermsCap words, verbatim and in order, when the opt-out is clear
// (opt_out false - today's behavior); an empty vector when it is set, so
// nothing but audio leaves the machine. Term-level shaping (length, word
// count, separator rules) stays with the per-provider request builders.
std::vector<std::string> CloudDictionaryKeyterms(const std::vector<std::string>& words,
                                                bool opt_out);
