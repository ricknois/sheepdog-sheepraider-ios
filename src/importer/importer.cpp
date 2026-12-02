#include "importer.h"

#include "disc_image.h"
#include "iso9660.h"
#include "wise_extract.h"
#include "zip_source.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;

namespace sdw::importer {

namespace {

std::string ToLowerAscii(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool HasSubdirCI(const fs::path &dir, const std::string &wantLower, fs::path *foundOut = nullptr) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
        return false;
    for (const auto &e : fs::directory_iterator(dir, ec)) {
        if (e.is_directory(ec) && ToLowerAscii(e.path().filename().string()) == wantLower) {
            if (foundOut)
                *foundOut = e.path();
            return true;
        }
    }
    return false;
}

bool HasFileCI(const fs::path &dir, const std::string &wantLower, fs::path *foundOut = nullptr) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
        return false;
    for (const auto &e : fs::directory_iterator(dir, ec)) {
        if (e.is_regular_file(ec) && ToLowerAscii(e.path().filename().string()) == wantLower) {
            if (foundOut)
                *foundOut = e.path();
            return true;
        }
    }
    return false;
}

bool IsGameTopDir(const std::string &nameLower) {
    return nameLower == "levels" || nameLower == "musics" || nameLower == "voices" ||
           nameLower == "references" || nameLower == "bonus" || nameLower == "languages";
}

bool CopyGameDirectory(const fs::path &srcDir, const fs::path &dstDir, ImportJob &job,
                       std::string &errOut) {
    std::error_code ec;
    std::vector<std::pair<fs::path, fs::path>> files;
    for (const auto &top : fs::directory_iterator(srcDir, ec)) {
        if (!top.is_directory(ec))
            continue;
        if (!IsGameTopDir(ToLowerAscii(top.path().filename().string())))
            continue;
        for (const auto &it : fs::recursive_directory_iterator(top.path(), ec)) {
            if (!it.is_regular_file(ec))
                continue;
            fs::path rel = fs::relative(it.path(), srcDir, ec);
            files.emplace_back(it.path(), dstDir / rel);
        }
    }
    if (files.empty()) {
        errOut = "Selected folder does not contain Sheep, Dog 'n' Wolf game data.";
        return false;
    }

    job.filesTotal.store(static_cast<int>(files.size()));
    for (size_t i = 0; i < files.size(); ++i) {
        if (job.cancelRequested.load(std::memory_order_relaxed)) {
            errOut = "Cancelled by user.";
            return false;
        }
        job.filesDone.store(static_cast<int>(i));
        job.progress.store(static_cast<float>(i) / static_cast<float>(files.size()));
        job.SetCurrentItem(fs::relative(files[i].second, dstDir, ec).string());

        fs::create_directories(files[i].second.parent_path(), ec);
        if (!fs::copy_file(files[i].first, files[i].second, fs::copy_options::overwrite_existing, ec)) {
            errOut = "Failed to copy " + files[i].first.string() + ": " + ec.message();
            return false;
        }
    }
    job.filesDone.store(static_cast<int>(files.size()));
    job.progress.store(1.0f);
    return true;
}

bool ExtractIsoTreeRecursive(Iso9660 &iso, const IsoEntry &dir, const fs::path &dstDir,
                             const std::string &relPrefix, ImportJob &job,
                             std::vector<std::pair<IsoEntry, fs::path>> &plan,
                             std::string &errOut) {
    std::vector<IsoEntry> children;
    if (!iso.ListDirectory(dir, children, &errOut))
        return false;
    for (const auto &c : children) {
        std::string nextRel = relPrefix.empty() ? c.name : (relPrefix + "/" + c.name);
        if (c.isDir) {
            if (relPrefix.empty() && !IsGameTopDir(ToLowerAscii(c.name)))
                continue;
            if (!ExtractIsoTreeRecursive(iso, c, dstDir / c.name, nextRel, job, plan, errOut))
                return false;
        } else {
            if (!relPrefix.empty())
                plan.emplace_back(c, dstDir / c.name);
        }
    }
    return true;
}

bool ImportFromDiscImage(const std::string &discPath, const fs::path &stagingDir, ImportJob &job,
                         float progressBase, float progressSpan, std::string &errOut) {
    DiscImage disc;
    if (!disc.Open(discPath, &errOut))
        return false;

    Iso9660 iso;
    if (!iso.Mount(&disc, &errOut))
        return false;

    /* Check if this is a PSX disc (has SYSTEM.CNF and no PC setup.exe / Levels) */
    IsoEntry entry;
    if (iso.FindPath("setup.exe", entry)) {
        job.phase.store(ImportPhase::ExtractingData);
        IsoFileReader reader(&disc, entry.lba, entry.size);
        WiseExtractOptions wopts;
        wopts.outputDir = stagingDir.string();
        wopts.gameDataOnly = true;
        wopts.cancelFlag = &job.cancelRequested;
        wopts.onProgress = [&](const WiseProgress &p) {
            job.filesDone.store(p.filesDone);
            job.filesTotal.store(p.filesTotal);
            job.SetCurrentItem(p.currentFile);
            if (p.filesTotal > 0) {
                float frac = static_cast<float>(p.filesDone) / static_cast<float>(p.filesTotal);
                job.progress.store(progressBase + frac * progressSpan);
            }
        };
        WiseExtractResult wres = WiseExtract(reader, wopts);
        if (!wres.ok) {
            errOut = wres.error;
            return false;
        }
        return true;
    }

    if (iso.FindPath("Levels", entry) && entry.isDir) {
        /* Disc already contains unpacked PC data folders directly */
        job.phase.store(ImportPhase::ExtractingData);
        std::vector<std::pair<IsoEntry, fs::path>> plan;
        if (!ExtractIsoTreeRecursive(iso, iso.Root(), stagingDir, "", job, plan, errOut))
            return false;
        job.filesTotal.store(static_cast<int>(plan.size()));
        std::vector<uint8_t> buf(65536);
        for (size_t i = 0; i < plan.size(); ++i) {
            if (job.cancelRequested.load(std::memory_order_relaxed)) {
                errOut = "Cancelled by user.";
                return false;
            }
            const auto &[e, outPath] = plan[i];
            job.filesDone.store(static_cast<int>(i));
            job.progress.store(progressBase +
                               (static_cast<float>(i) / static_cast<float>(plan.size())) * progressSpan);
            job.SetCurrentItem(e.name);

            std::error_code ec;
            fs::create_directories(outPath.parent_path(), ec);
            FILE *fp = std::fopen(outPath.string().c_str(), "wb");
            if (!fp) {
                errOut = "Cannot create file: " + outPath.string();
                return false;
            }
            IsoFileReader r(&disc, e.lba, e.size);
            uint64_t off = 0;
            while (off < e.size) {
                size_t got = r.ReadAt(off, buf.data(), buf.size());
                if (got == 0)
                    break;
                if (std::fwrite(buf.data(), 1, got, fp) != got) {
                    std::fclose(fp);
                    errOut = "Write error: " + outPath.string();
                    return false;
                }
                off += got;
            }
            std::fclose(fp);
        }
        job.filesDone.store(static_cast<int>(plan.size()));
        return true;
    }

    if (iso.FindPath("SYSTEM.CNF", entry)) {
        errOut = "PlayStation 1 disc detected. Please provide the PC version of Sheep, Dog 'n' Wolf (Sheep Raider).";
        return false;
    }

    errOut = "Disc image does not contain setup.exe or a Levels/ directory.";
    return false;
}

bool ImportFromZip(const std::string &zipPath, const fs::path &stagingDir,
                   const fs::path &tmpDir, ImportJob &job, std::string &errOut) {
    ZipArchive zip;
    if (!zip.Open(zipPath, &errOut))
        return false;

    const auto &entries = zip.Entries();

    /* Case 1: ZIP contains a disc image (.mdf, .iso, .bin) or setup.exe */
    const ZipEntry *discEntry = nullptr;
    const ZipEntry *setupEntry = nullptr;
    for (const auto &e : entries) {
        if (e.isDir)
            continue;
        std::string low = ToLowerAscii(e.name);
        if (low.size() >= 4) {
            std::string ext = low.substr(low.size() - 4);
            if (ext == ".mdf" || ext == ".iso" || ext == ".bin") {
                if (!discEntry || e.uncompressedSize > discEntry->uncompressedSize)
                    discEntry = &e;
            }
        }
        std::string fname = ToLowerAscii(fs::path(e.name).filename().string());
        if (fname == "setup.exe" && e.uncompressedSize > 10 * 1024 * 1024) {
            setupEntry = &e;
        }
    }

    if (discEntry) {
        job.phase.store(ImportPhase::UnpackingZip);
        job.SetCurrentItem(discEntry->name);
        fs::path tempImg = tmpDir / fs::path(discEntry->name).filename();
        bool ok = zip.ExtractEntryToFile(
            *discEntry, tempImg.string(), &job.cancelRequested,
            [&](uint64_t done, uint64_t total) {
                if (total > 0)
                    job.progress.store(0.5f * static_cast<float>(done) / static_cast<float>(total));
            },
            &errOut);
        zip.Close();
        if (!ok)
            return false;

        bool discOk = ImportFromDiscImage(tempImg.string(), stagingDir, job, 0.5f, 0.45f, errOut);
        std::error_code ec;
        fs::remove(tempImg, ec);
        return discOk;
    }

    if (setupEntry) {
        job.phase.store(ImportPhase::UnpackingZip);
        job.SetCurrentItem(setupEntry->name);
        fs::path tempExe = tmpDir / "setup.exe";
        bool ok = zip.ExtractEntryToFile(
            *setupEntry, tempExe.string(), &job.cancelRequested,
            [&](uint64_t done, uint64_t total) {
                if (total > 0)
                    job.progress.store(0.5f * static_cast<float>(done) / static_cast<float>(total));
            },
            &errOut);
        zip.Close();
        if (!ok)
            return false;

        job.phase.store(ImportPhase::ExtractingData);
        FileByteReader reader;
        if (!reader.Open(tempExe.string(), &errOut))
            return false;
        WiseExtractOptions wopts;
        wopts.outputDir = stagingDir.string();
        wopts.gameDataOnly = true;
        wopts.cancelFlag = &job.cancelRequested;
        wopts.onProgress = [&](const WiseProgress &p) {
            job.filesDone.store(p.filesDone);
            job.filesTotal.store(p.filesTotal);
            job.SetCurrentItem(p.currentFile);
            if (p.filesTotal > 0)
                job.progress.store(0.5f + 0.45f * static_cast<float>(p.filesDone) / static_cast<float>(p.filesTotal));
        };
        WiseExtractResult wres = WiseExtract(reader, wopts);
        reader.Close();
        std::error_code ec;
        fs::remove(tempExe, ec);
        if (!wres.ok) {
            errOut = wres.error;
            return false;
        }
        return true;
    }

    /* Case 2: ZIP contains an already-installed game folder (find common prefix above Levels/) */
    std::string prefix;
    bool hasLevels = false;
    for (const auto &e : entries) {
        std::string low = ToLowerAscii(e.name);
        size_t pos = low.find("levels/");
        if (pos != std::string::npos && (pos == 0 || low[pos - 1] == '/')) {
            prefix = e.name.substr(0, pos);
            hasLevels = true;
            break;
        }
    }
    if (!hasLevels) {
        errOut = "ZIP archive does not contain a disc image (.mdf/.iso/.bin), setup.exe, or Levels/ folder.";
        return false;
    }

    std::vector<const ZipEntry *> gameEntries;
    for (const auto &e : entries) {
        if (e.isDir)
            continue;
        if (e.name.size() <= prefix.size() || e.name.compare(0, prefix.size(), prefix) != 0)
            continue;
        std::string rel = e.name.substr(prefix.size());
        if (rel.find("..") != std::string::npos)
            continue;
        size_t slash = rel.find('/');
        if (slash == std::string::npos)
            continue;
        if (IsGameTopDir(ToLowerAscii(rel.substr(0, slash))))
            gameEntries.push_back(&e);
    }

    job.phase.store(ImportPhase::ExtractingData);
    job.filesTotal.store(static_cast<int>(gameEntries.size()));
    for (size_t i = 0; i < gameEntries.size(); ++i) {
        if (job.cancelRequested.load(std::memory_order_relaxed)) {
            errOut = "Cancelled by user.";
            return false;
        }
        const ZipEntry *e = gameEntries[i];
        std::string rel = e->name.substr(prefix.size());
        job.filesDone.store(static_cast<int>(i));
        job.progress.store(0.95f * static_cast<float>(i) / static_cast<float>(gameEntries.size()));
        job.SetCurrentItem(rel);

        if (!zip.ExtractEntryToFile(*e, (stagingDir / rel).string(), &job.cancelRequested, nullptr, &errOut))
            return false;
    }
    job.filesDone.store(static_cast<int>(gameEntries.size()));
    return true;
}

/* Promote staged game folders into final outputDir atomically per top-level folder. */
bool PromoteStaging(const fs::path &stagingDir, const fs::path &outputDir, std::string &errOut) {
    std::error_code ec;
    fs::create_directories(outputDir, ec);
    for (const auto &entry : fs::directory_iterator(stagingDir, ec)) {
        fs::path target = outputDir / entry.path().filename();
        fs::remove_all(target, ec);
        fs::rename(entry.path(), target, ec);
        if (ec) {
            errOut = "Failed to move staged data to " + target.string() + ": " + ec.message();
            return false;
        }
    }
    return true;
}

} // namespace

SourceKind Import_DetectSource(const std::string &path) {
    std::error_code ec;
    fs::path p(path);
    if (fs::is_directory(p, ec)) {
        if (HasSubdirCI(p, "levels"))
            return SourceKind::InstalledFolder;
        return SourceKind::Unknown;
    }
    if (!fs::is_regular_file(p, ec))
        return SourceKind::Unknown;

    std::string ext = ToLowerAscii(p.extension().string());
    if (ext == ".zip")
        return SourceKind::Zip;
    if (ext == ".mdf" || ext == ".mds" || ext == ".iso" || ext == ".bin" || ext == ".cue")
        return SourceKind::DiscImage;
    if (ext == ".exe")
        return SourceKind::WiseSetupExe;
    return SourceKind::Unknown;
}

ValidationReport Import_Validate(const std::string &dir) {
    ValidationReport rep;
    std::error_code ec;
    fs::path root(dir);

    fs::path levelsDir;
    if (!HasSubdirCI(root, "levels", &levelsDir)) {
        rep.summary = "Missing Levels/ directory.";
        return rep;
    }

    for (int i = 0; i <= 17; ++i) {
        char name[16];
        std::snprintf(name, sizeof(name), "lvl-%02d", i);
        if (HasSubdirCI(levelsDir, name))
            rep.levelFoldersFound++;
    }

    fs::path refsDir;
    if (HasSubdirCI(root, "references", &refsDir)) {
        rep.hasReferences = HasFileCI(refsDir, "musicvoice.bsv");
    }

    fs::path musicsDir;
    if (HasSubdirCI(root, "musics", &musicsDir)) {
        for (const auto &e : fs::directory_iterator(musicsDir, ec)) {
            if (e.is_regular_file(ec) && ToLowerAscii(e.path().extension().string()) == ".wav") {
                rep.hasMusics = true;
                break;
            }
        }
    }

    rep.hasBonus = HasSubdirCI(root, "bonus");

    fs::path voicesDir;
    if (HasSubdirCI(root, "voices", &voicesDir)) {
        for (const auto &e : fs::directory_iterator(voicesDir, ec)) {
            if (e.is_directory(ec))
                rep.voiceLanguages.push_back(ToLowerAscii(e.path().filename().string()));
        }
        std::sort(rep.voiceLanguages.begin(), rep.voiceLanguages.end());
    }

    rep.valid = (rep.levelFoldersFound >= 16) && rep.hasReferences;
    if (rep.valid) {
        rep.summary = "Valid PC game data (" + std::to_string(rep.levelFoldersFound) +
                      " levels, " + std::to_string(rep.voiceLanguages.size()) + " voice languages).";
    } else {
        rep.summary = "Incomplete game data: found " + std::to_string(rep.levelFoldersFound) +
                      " levels, references=" + (rep.hasReferences ? "ok" : "missing") + ".";
    }
    return rep;
}

bool Import_Run(ImportJob &job) {
    job.phase.store(ImportPhase::Inspecting);
    job.progress.store(0.0f);
    job.filesDone.store(0);
    job.filesTotal.store(0);
    job.SetError("");
    job.SetCurrentItem("");

    SourceKind kind = Import_DetectSource(job.sourcePath);
    if (kind == SourceKind::Unknown) {
        job.SetError("Unsupported game source. Provide a .zip, .mdf, .iso, .bin/.cue, setup.exe, or installed folder.");
        job.phase.store(ImportPhase::Failed);
        return false;
    }

    fs::path outDir(job.outputDir);
    fs::path stagingDir = outDir / ".import_staging";
    fs::path tmpDir = outDir / ".import_tmp";
    std::error_code ec;
    fs::remove_all(stagingDir, ec);
    fs::remove_all(tmpDir, ec);
    fs::create_directories(stagingDir, ec);
    fs::create_directories(tmpDir, ec);

    std::string err;
    bool ok = false;

    switch (kind) {
        case SourceKind::InstalledFolder:
            job.phase.store(ImportPhase::ExtractingData);
            ok = CopyGameDirectory(fs::path(job.sourcePath), stagingDir, job, err);
            break;
        case SourceKind::DiscImage:
            ok = ImportFromDiscImage(job.sourcePath, stagingDir, job, 0.0f, 0.95f, err);
            break;
        case SourceKind::Zip:
            ok = ImportFromZip(job.sourcePath, stagingDir, tmpDir, job, err);
            break;
        case SourceKind::WiseSetupExe: {
            job.phase.store(ImportPhase::ExtractingData);
            FileByteReader reader;
            if (reader.Open(job.sourcePath, &err)) {
                WiseExtractOptions wopts;
                wopts.outputDir = stagingDir.string();
                wopts.gameDataOnly = true;
                wopts.cancelFlag = &job.cancelRequested;
                wopts.onProgress = [&](const WiseProgress &p) {
                    job.filesDone.store(p.filesDone);
                    job.filesTotal.store(p.filesTotal);
                    job.SetCurrentItem(p.currentFile);
                    if (p.filesTotal > 0)
                        job.progress.store(0.95f * static_cast<float>(p.filesDone) / static_cast<float>(p.filesTotal));
                };
                WiseExtractResult wres = WiseExtract(reader, wopts);
                ok = wres.ok;
                if (!ok)
                    err = wres.error;
            }
            break;
        }
        default:
            break;
    }

    fs::remove_all(tmpDir, ec);

    if (!ok) {
        fs::remove_all(stagingDir, ec);
        if (job.cancelRequested.load(std::memory_order_relaxed)) {
            job.SetError("Cancelled.");
            job.phase.store(ImportPhase::Cancelled);
        } else {
            job.SetError(err);
            job.phase.store(ImportPhase::Failed);
        }
        return false;
    }

    job.phase.store(ImportPhase::Validating);
    job.progress.store(0.96f);
    ValidationReport rep = Import_Validate(stagingDir.string());
    if (!rep.valid) {
        fs::remove_all(stagingDir, ec);
        job.SetError("Extracted data failed validation: " + rep.summary);
        job.phase.store(ImportPhase::Failed);
        return false;
    }

    job.phase.store(ImportPhase::Finalizing);
    job.progress.store(0.98f);
    if (!PromoteStaging(stagingDir, outDir, err)) {
        fs::remove_all(stagingDir, ec);
        job.SetError(err);
        job.phase.store(ImportPhase::Failed);
        return false;
    }
    fs::remove_all(stagingDir, ec);

    job.progress.store(1.0f);
    job.phase.store(ImportPhase::Done);
    return true;
}

} // namespace sdw::importer
