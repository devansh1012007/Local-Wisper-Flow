#pragma once

#include <string>

std::string GetDataDir();
std::string GetExeDir();
std::string ResolveModelPath(const std::string& configured_path);

// P2 (FR-01/FR-02): the config path, seeding a fresh data dir from a
// default config.json sitting next to the binary (the packaged layout) on
// first run. Shared by the daemon, the TUI and every CLI subcommand so the
// packaged defaults (dictation key, model path) apply no matter which
// command runs first.
std::string ConfigPathWithSeeding(const std::string& data_dir);
