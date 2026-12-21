#pragma once

#include <string>

namespace lwf {

class CrashReporter {
public:
    static std::string WriteCrashReport(const std::string& logs_dir,
                                        const std::string& exception_code,
                                        const std::string& fsm_state,
                                        const std::string& detail);
    static bool HasCrashReports(const std::string& logs_dir);
    static std::string FindUnseenCrash(const std::string& logs_dir);
    static bool MarkSeen(const std::string& crash_path);
    // R12-7: delete crash-<ts>.txt / crash-<ts>.seen.txt files older than
    // 30 days and cap how many may remain (oldest removed first). Called
    // from the daemon-start scan (FindUnseenCrash).
    static void PruneOldCrashFiles(const std::string& logs_dir);
};

}
