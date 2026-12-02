#pragma once

#include "disc_image.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace sdw::importer {

struct WiseProgress {
    int filesDone = 0;
    int filesTotal = 0;
    std::string currentFile;
};

struct WiseExtractOptions {
    std::string outputDir;
    /* Only extract game data directories (Levels, Musics, Voices, References, Bonus). */
    bool gameDataOnly = true;
    const std::atomic<bool> *cancelFlag = nullptr;
    std::function<void(const WiseProgress &)> onProgress;
};

struct WiseExtractResult {
    bool ok = false;
    bool cancelled = false;
    int filesExtracted = 0;
    int filesSkipped = 0;
    uint64_t bytesWritten = 0;
    std::string error;
};

/* Extracts a Wise Installation System setup.exe directly from any ByteReader (file or ISO stream). */
WiseExtractResult WiseExtract(ByteReader &reader, const WiseExtractOptions &opts);

} // namespace sdw::importer
