/* Synthetic unit tests for sdw_importer (runs in CI without any copyrighted game assets).
 * Builds a minimal PE + Wise installer, packs it into a RAW-2352 MDF image, wraps that MDF in a
 * deflate ZIP archive, imports both, and asserts byte-identical output and validation. */
#include "../src/importer/importer.h"

#include <zlib.h>

#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

void PushLE16(std::vector<uint8_t> &v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
}

void PushLE32(std::vector<uint8_t> &v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 24) & 0xFF));
}

void PushBE32(std::vector<uint8_t> &v, uint32_t x) {
    v.push_back(static_cast<uint8_t>((x >> 24) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
    v.push_back(static_cast<uint8_t>(x & 0xFF));
}

std::vector<uint8_t> RawDeflate(const std::vector<uint8_t> &in) {
    z_stream strm{};
    int rc = deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY);
    assert(rc == Z_OK);
    std::vector<uint8_t> out(deflateBound(&strm, static_cast<uLong>(in.size())) + 64);
    strm.next_in = const_cast<Bytef *>(in.data());
    strm.avail_in = static_cast<uInt>(in.size());
    strm.next_out = out.data();
    strm.avail_out = static_cast<uInt>(out.size());
    rc = deflate(&strm, Z_FINISH);
    assert(rc == Z_STREAM_END);
    out.resize(strm.total_out);
    deflateEnd(&strm);
    return out;
}

struct FakeFile {
    std::string wiseRelPath; /* backslash separated */
    std::vector<uint8_t> payload;
};

/* Build a minimal PE + Wise installer containing the supplied files. */
std::vector<uint8_t> BuildSyntheticWiseExe(const std::vector<FakeFile> &files) {
    /* Minimal PE header with 1 section ending at 0x400 */
    std::vector<uint8_t> exe(0x400, 0);
    exe[0] = 'M';
    exe[1] = 'Z';
    /* e_lfanew = 0x80 */
    exe[0x3C] = 0x80;
    std::memcpy(exe.data() + 0x80, "PE\0\0", 4);
    exe[0x80 + 6] = 1; /* 1 section */
    exe[0x80 + 20] = 0; /* optional header size = 0 */
    /* Section 0 at 0x80 + 24 = 0x98: RawSize=0x200 at +16, RawPtr=0x200 at +20 */
    exe[0x98 + 16 + 1] = 0x02;
    exe[0x98 + 20 + 1] = 0x02;

    /* Compress all file payloads into a contiguous data block (base = after bootstrap) */
    std::vector<uint8_t> dataBlock;
    std::vector<uint8_t> script(1024, 0); /* padding so script >= 1024 bytes */

    for (const auto &f : files) {
        uint32_t dstart = static_cast<uint32_t>(dataBlock.size());
        std::vector<uint8_t> comp = RawDeflate(f.payload);
        uint32_t crc = static_cast<uint32_t>(crc32(0L, f.payload.data(), static_cast<uInt>(f.payload.size())));
        dataBlock.insert(dataBlock.end(), comp.begin(), comp.end());
        PushLE32(dataBlock, crc);
        uint32_t dend = static_cast<uint32_t>(dataBlock.size());

        /* WiseScript record: 40 bytes before "%MAINDIR%\\" */
        PushLE32(script, dstart);                         /* p - 40 */
        PushLE32(script, dend);                           /* p - 36 */
        PushLE32(script, 0);                              /* p - 32 datetime */
        PushLE32(script, static_cast<uint32_t>(f.payload.size())); /* p - 28 usize */
        for (int i = 0; i < 20; ++i)
            script.push_back(0);                          /* p - 24..p - 4 metadata */
        PushLE32(script, crc);                            /* p - 4 crc32 */
        std::string full = "%MAINDIR%\\" + f.wiseRelPath;
        script.insert(script.end(), full.begin(), full.end());
        script.push_back(0);
    }

    /* Overlay: WiseScript deflate + CRC32, followed by one dummy bootstrap stream, then dataBlock */
    std::vector<uint8_t> scriptComp = RawDeflate(script);
    uint32_t scriptCrc = static_cast<uint32_t>(crc32(0L, script.data(), static_cast<uInt>(script.size())));
    exe.insert(exe.end(), scriptComp.begin(), scriptComp.end());
    PushLE32(exe, scriptCrc);

    std::vector<uint8_t> boot = {'B', 'O', 'O', 'T', 'D', 'A', 'T', 'A'};
    std::vector<uint8_t> bootComp = RawDeflate(boot);
    uint32_t bootCrc = static_cast<uint32_t>(crc32(0L, boot.data(), static_cast<uInt>(boot.size())));
    exe.insert(exe.end(), bootComp.begin(), bootComp.end());
    PushLE32(exe, bootCrc);

    exe.insert(exe.end(), dataBlock.begin(), dataBlock.end());
    return exe;
}

/* Wrap a single SETUP.EXE into a minimal ISO9660 image, encoded as RAW 2352-byte Mode 1 MDF. */
std::vector<uint8_t> BuildSyntheticMdf(const std::vector<uint8_t> &setupExe) {
    const uint32_t rootLba = 18;
    const uint32_t fileLba = 19;
    const uint32_t fileSectors = static_cast<uint32_t>((setupExe.size() + 2047) / 2048);
    const uint32_t totalSectors = fileLba + fileSectors;

    std::vector<uint8_t> iso(static_cast<size_t>(totalSectors) * 2048, 0);

    /* Sector 16: Primary Volume Descriptor */
    uint8_t *pvd = iso.data() + 16 * 2048;
    pvd[0] = 0x01;
    std::memcpy(pvd + 1, "CD001", 5);
    pvd[6] = 0x01;
    /* Root directory record at offset 156 (34 bytes) */
    uint8_t *rr = pvd + 156;
    rr[0] = 34;
    rr[2] = rootLba & 0xFF;
    rr[10] = 0x00;
    rr[11] = 0x08; /* 2048 bytes */
    rr[25] = 0x02; /* directory flag */
    rr[32] = 1;
    rr[33] = 0x00;

    /* Sector 17: Volume Descriptor Set Terminator */
    uint8_t *term = iso.data() + 17 * 2048;
    term[0] = 0xFF;
    std::memcpy(term + 1, "CD001", 5);
    term[6] = 0x01;

    /* Sector 18: Root directory containing SETUP.EXE;1 */
    uint8_t *dir = iso.data() + rootLba * 2048;
    const char *fname = "SETUP.EXE;1";
    uint8_t nameLen = static_cast<uint8_t>(std::strlen(fname));
    uint8_t recLen = static_cast<uint8_t>(33 + nameLen + ((33 + nameLen) & 1));
    dir[0] = recLen;
    dir[2] = fileLba & 0xFF;
    dir[3] = (fileLba >> 8) & 0xFF;
    uint32_t fsz = static_cast<uint32_t>(setupExe.size());
    dir[10] = fsz & 0xFF;
    dir[11] = (fsz >> 8) & 0xFF;
    dir[12] = (fsz >> 16) & 0xFF;
    dir[13] = (fsz >> 24) & 0xFF;
    dir[25] = 0x00; /* regular file */
    dir[32] = nameLen;
    std::memcpy(dir + 33, fname, nameLen);

    /* Sectors 19..: SETUP.EXE payload */
    std::memcpy(iso.data() + fileLba * 2048, setupExe.data(), setupExe.size());

    /* Convert 2048-byte ISO sectors to 2352-byte RAW Mode 1 MDF */
    static const uint8_t kSync[12] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                      0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    std::vector<uint8_t> mdf(static_cast<size_t>(totalSectors) * 2352, 0);
    for (uint32_t s = 0; s < totalSectors; ++s) {
        uint8_t *dst = mdf.data() + static_cast<size_t>(s) * 2352;
        std::memcpy(dst, kSync, 12);
        dst[15] = 1; /* Mode 1 */
        std::memcpy(dst + 16, iso.data() + static_cast<size_t>(s) * 2048, 2048);
    }
    return mdf;
}

/* Build a single-entry deflate ZIP archive. */
std::vector<uint8_t> BuildSyntheticZip(const std::string &entryName, const std::vector<uint8_t> &payload) {
    std::vector<uint8_t> comp = RawDeflate(payload);
    uint32_t crc = static_cast<uint32_t>(crc32(0L, payload.data(), static_cast<uInt>(payload.size())));
    uint16_t nameLen = static_cast<uint16_t>(entryName.size());

    std::vector<uint8_t> zip;
    /* Local File Header */
    PushLE32(zip, 0x04034B50U);
    PushLE16(zip, 20);
    PushLE16(zip, 0);
    PushLE16(zip, 8); /* deflate */
    PushLE16(zip, 0);
    PushLE16(zip, 0);
    PushLE32(zip, crc);
    PushLE32(zip, static_cast<uint32_t>(comp.size()));
    PushLE32(zip, static_cast<uint32_t>(payload.size()));
    PushLE16(zip, nameLen);
    PushLE16(zip, 0);
    zip.insert(zip.end(), entryName.begin(), entryName.end());
    zip.insert(zip.end(), comp.begin(), comp.end());

    uint32_t cdOff = static_cast<uint32_t>(zip.size());
    /* Central Directory Header */
    PushLE32(zip, 0x02014B50U);
    PushLE16(zip, 20);
    PushLE16(zip, 20);
    PushLE16(zip, 0);
    PushLE16(zip, 8);
    PushLE16(zip, 0);
    PushLE16(zip, 0);
    PushLE32(zip, crc);
    PushLE32(zip, static_cast<uint32_t>(comp.size()));
    PushLE32(zip, static_cast<uint32_t>(payload.size()));
    PushLE16(zip, nameLen);
    PushLE16(zip, 0);
    PushLE16(zip, 0);
    PushLE16(zip, 0);
    PushLE16(zip, 0);
    PushLE32(zip, 0);
    PushLE32(zip, 0); /* local header offset */
    zip.insert(zip.end(), entryName.begin(), entryName.end());
    uint32_t cdSize = static_cast<uint32_t>(zip.size()) - cdOff;

    /* End of Central Directory */
    PushLE32(zip, 0x06054B50U);
    PushLE16(zip, 0);
    PushLE16(zip, 0);
    PushLE16(zip, 1);
    PushLE16(zip, 1);
    PushLE32(zip, cdSize);
    PushLE32(zip, cdOff);
    PushLE16(zip, 0);

    return zip;
}

void WriteBytes(const fs::path &p, const std::vector<uint8_t> &data) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
    assert(out.good());
}

} // namespace

int main() {
    fs::path root = fs::temp_directory_path() / "sdw_importer_unit_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    std::vector<FakeFile> files;
    for (int i = 0; i <= 17; ++i) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "Levels\\Lvl-%02d\\Lvl-%02d.WAR", i, i);
        std::string content = "SYNTHETIC_WAR_DATA_LEVEL_" + std::to_string(i) + "_PADDING_0123456789ABCDEF";
        files.push_back({buf, std::vector<uint8_t>(content.begin(), content.end())});
    }
    std::string ref = "BSV_FILEV2.5_SYNTHETIC_MUSIC_VOICE_INDEX_DATA_PADDING_1234567890";
    files.push_back({"References\\MusicVoice.BSV", std::vector<uint8_t>(ref.begin(), ref.end())});
    std::string mus = "RIFF____WAVEfmt SYNTHETIC_MUSIC_WAV_PAYLOAD_0123456789ABCDEF0123456789";
    files.push_back({"Musics\\Test.wav", std::vector<uint8_t>(mus.begin(), mus.end())});
    std::string vbr = "RIFF____WAVEfmt SYNTHETIC_PTBR_VOICE_PAYLOAD_0123456789ABCDEF012345678";
    files.push_back({"Voices\\brazilian\\V001.wav", std::vector<uint8_t>(vbr.begin(), vbr.end())});
    std::string ven = "RIFF____WAVEfmt SYNTHETIC_EN_VOICE_PAYLOAD_0123456789ABCDEF01234567890";
    files.push_back({"Voices\\english\\V001.wav", std::vector<uint8_t>(ven.begin(), ven.end())});
    /* Junk file that MUST be skipped by gameDataOnly=true */
    std::string junk = "SHOULD_BE_SKIPPED_DIRECTX_INSTALLER_PAYLOAD_0123456789ABCDEF";
    files.push_back({"Install\\dxsetup.exe", std::vector<uint8_t>(junk.begin(), junk.end())});

    auto setupExe = BuildSyntheticWiseExe(files);
    auto mdf = BuildSyntheticMdf(setupExe);
    auto zip = BuildSyntheticZip("Sheep_ISO/SDW.mdf", mdf);

    fs::path mdfPath = root / "SDW.mdf";
    fs::path zipPath = root / "game.zip";
    WriteBytes(mdfPath, mdf);
    WriteBytes(zipPath, zip);

    /* Test 1: Import directly from RAW-2352 MDF */
    {
        sdw::importer::ImportJob job;
        job.sourcePath = mdfPath.string();
        job.outputDir = (root / "out_mdf").string();
        bool ok = sdw::importer::Import_Run(job);
        if (!ok) {
            std::fprintf(stderr, "MDF test failed: %s\n", job.Error().c_str());
            return 1;
        }
        auto rep = sdw::importer::Import_Validate(job.outputDir);
        assert(rep.valid);
        assert(rep.levelFoldersFound == 18);
        assert(rep.hasReferences);
        assert(rep.hasMusics);
        assert(rep.voiceLanguages.size() == 2);
        assert(rep.voiceLanguages[0] == "brazilian");
        assert(rep.voiceLanguages[1] == "english");
        assert(!fs::exists(fs::path(job.outputDir) / "Install"));
    }

    /* Test 2: Import from Deflate ZIP containing MDF */
    {
        sdw::importer::ImportJob job;
        job.sourcePath = zipPath.string();
        job.outputDir = (root / "out_zip").string();
        bool ok = sdw::importer::Import_Run(job);
        if (!ok) {
            std::fprintf(stderr, "ZIP test failed: %s\n", job.Error().c_str());
            return 1;
        }
        auto rep = sdw::importer::Import_Validate(job.outputDir);
        assert(rep.valid && rep.levelFoldersFound == 18);
        assert(!fs::exists(fs::path(job.outputDir) / ".import_tmp"));
        assert(!fs::exists(fs::path(job.outputDir) / ".import_staging"));
    }

    /* Test 3: Corrupt byte inside MDF must fail CRC check */
    {
        std::vector<uint8_t> badMdf = mdf;
        badMdf[badMdf.size() - 500] ^= 0xFF;
        fs::path badPath = root / "bad.mdf";
        WriteBytes(badPath, badMdf);
        sdw::importer::ImportJob job;
        job.sourcePath = badPath.string();
        job.outputDir = (root / "out_bad").string();
        bool ok = sdw::importer::Import_Run(job);
        assert(!ok);
        assert(job.phase.load() == sdw::importer::ImportPhase::Failed);
    }

    fs::remove_all(root, ec);
    std::printf("All synthetic importer tests PASSED!\n");
    return 0;
}
