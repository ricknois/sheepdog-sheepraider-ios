#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace sdw::importer {

enum class SourceKind {
    Unknown,
    Zip,
    DiscImage,       /* .mdf, .mds, .iso, .bin, .cue */
    WiseSetupExe,    /* standalone setup.exe */
    InstalledFolder, /* directory containing Levels/ */
};

enum class ImportPhase {
    Idle,
    Inspecting,
    UnpackingZip,
    ExtractingData,
    Validating,
    Finalizing,
    Done,
    Cancelled,
    Failed,
};

struct ValidationReport {
    bool valid = false;
    int levelFoldersFound = 0;
    bool hasReferences = false;
    bool hasMusics = false;
    bool hasBonus = false;
    std::vector<std::string> voiceLanguages; /* e.g. "brazilian", "english", "italian", "spanish" */
    std::string summary;
};

struct ImportJob {
    std::string sourcePath;
    std::string outputDir;

    std::atomic<ImportPhase> phase{ImportPhase::Idle};
    std::atomic<float> progress{0.0f};
    std::atomic<int> filesDone{0};
    std::atomic<int> filesTotal{0};
    std::atomic<bool> cancelRequested{false};

    void SetCurrentItem(const std::string &s) {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_currentItem = s;
    }
    std::string CurrentItem() const {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_currentItem;
    }

    void SetError(const std::string &s) {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_error = s;
    }
    std::string Error() const {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_error;
    }

    bool Finished() const {
        ImportPhase p = phase.load(std::memory_order_acquire);
        return p == ImportPhase::Done || p == ImportPhase::Cancelled || p == ImportPhase::Failed;
    }

private:
    mutable std::mutex m_mutex;
    std::string m_currentItem;
    std::string m_error;
};

SourceKind Import_DetectSource(const std::string &path);

/* Runs the full import atomically (stages in outputDir/.staging, validates, then promotes). */
bool Import_Run(ImportJob &job);

/* Validates an extracted or installed PC game data folder. */
ValidationReport Import_Validate(const std::string &dir);

} // namespace sdw::importer
