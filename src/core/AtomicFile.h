#pragma once

#include <string>

namespace lwf {

bool WriteAtomic(const std::string& path, const std::string& content);

// R02-4 (review 2026-12-21): a fixed "<path>.tmp" is shared by every writer,
// so two processes racing on the same store (daemon + TUI) can interleave
// writes through it even with per-process mutexes. Every tmp is now unique
// per write: "<path>.tmp.<pid>.<counter>".
std::string UniqueTmpPath(const std::string& path);

// R02-5: flush the file's OS buffers to disk. Call on the tmp file after
// the stream is closed and before the rename - a crash right after the
// rename must never leave a zero-length final file. Returns false when the
// file cannot be opened or the sync fails.
bool SyncFileToDisk(const std::string& path);

// R02-5: fsync the parent directory so the rename itself is durable
// (POSIX-only concept; a no-op that reports success on Windows). Best
// effort - callers ignore the result.
bool SyncParentDirectory(const std::string& path);

}
