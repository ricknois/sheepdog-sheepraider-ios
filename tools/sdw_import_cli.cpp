/* CLI utility to test Sheep, Dog 'n' Wolf game data import on desktop/CI.
 * Usage: sdw_import <source(.zip|.mdf|.mds|.iso|.bin|.cue|setup.exe|folder)> <output_dir> */
#include "../src/importer/importer.h"

#include <cstdio>
#include <thread>

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: %s <source> <output_dir>\n", argv[0]);
        return 2;
    }

    sdw::importer::ImportJob job;
    job.sourcePath = argv[1];
    job.outputDir = argv[2];

    std::printf("Importing: %s -> %s\n", job.sourcePath.c_str(), job.outputDir.c_str());

    bool ok = sdw::importer::Import_Run(job);
    if (!ok) {
        std::fprintf(stderr, "ERROR: %s\n", job.Error().c_str());
        return 1;
    }

    auto rep = sdw::importer::Import_Validate(job.outputDir);
    std::printf("OK: %s\n", rep.summary.c_str());
    std::printf("  Levels: %d | Musics: %s | References: %s | Bonus: %s\n",
                rep.levelFoldersFound,
                rep.hasMusics ? "yes" : "no",
                rep.hasReferences ? "yes" : "no",
                rep.hasBonus ? "yes" : "no");
    std::printf("  Voices:");
    for (const auto &v : rep.voiceLanguages)
        std::printf(" %s", v.c_str());
    std::printf("\n");
    return rep.valid ? 0 : 1;
}
