/* In-process iOS / iPadOS front-end for Sheep, Dog 'n' Wolf: Rewooled (Sheep Raider).
 *
 * Replaces the desktop multi-process SheepLauncher on iOS: runs inside the same app bundle
 * before calling Game_Main(). Provides Files-based game import (.zip/.mdf/.iso/.bin/.cue/folder),
 * PC-style video/aspect/FPS/MSAA settings, independent PT-BR/EN/ES/IT text & voice language
 * selection, MFi/PlayStation/Xbox controller status, and virtual touch pad settings. */

#include <SDL3/SDL.h>

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

#include "../importer/importer.h"
#include "../platform/ios/ios_picker.h"
#include "../platform/ios/ios_platform.h"
#include "../platform/options.h"
#include "../platform/save_store.h"

#include "sdw_banner_png.h"
#include "sdw_credits_txt.h"
#include "sdw_launcher_font.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

extern int Game_Main(int argc, char **argv); /* src/app/app_main.cpp */

namespace {

constexpr const char *kLangCfgKey = "CfgGame";
constexpr unsigned kRegSz = 1;

struct BuiltinLang {
    const char *label;     /* shown in UI */
    const char *saveName;  /* exact UTF-8 name expected by src/engine/langpack.cpp */
};

/* Matches g_sceneWheelLanguageNames decoded to UTF-8 in langpack.cpp */
const BuiltinLang kBuiltinLangs[] = {
    {"Portugu\xC3\xAAs Brasileiro", "Portugu\xC3\xAAs Brasileiro"},
    {"English", "english"},
    {"Espa\xC3\xB1ol", "espa\xC3\xB1ol"},
    {"Italiano", "italIAno"},
};

std::string LoadLangKey(const char *name) {
    char buf[256];
    unsigned type = 0, size = sizeof(buf) - 1;
    SaveKey *key = Save_OpenKey(kLangCfgKey);
    if (!key)
        return {};
    int r = Save_QueryValue(key, name, &type, buf, &size);
    Save_CloseKey(key);
    if (r != SAVE_OK || type != kRegSz)
        return {};
    buf[size < sizeof(buf) ? size : sizeof(buf) - 1] = 0;
    return std::string(buf);
}

void SaveLangKey(const char *name, const std::string &val) {
    SaveKey *key = Save_OpenKey(kLangCfgKey);
    if (!key)
        return;
    Save_SetValue(key, name, kRegSz, val.c_str(), static_cast<unsigned>(val.size()) + 1);
    Save_CloseKey(key);
}

struct LangChoiceList {
    std::vector<std::string> labels;
    std::vector<std::string> saveNames;
    int textIdx = 0;
    int voiceIdx = 0; /* 0 = Same as text ("") */
};

void LoadLanguageChoices(LangChoiceList &list, const std::string &gameDataDir) {
    list.labels.clear();
    list.saveNames.clear();

    for (const auto &b : kBuiltinLangs) {
        list.labels.push_back(b.label);
        list.saveNames.push_back(b.saveName);
    }

    /* Also discover custom Language Packs placed in Documents/GameData/Languages/ */
    std::error_code ec;
    fs::path packsDir = fs::path(gameDataDir) / "Languages";
    if (fs::is_directory(packsDir, ec)) {
        for (const auto &entry : fs::directory_iterator(packsDir, ec)) {
            if (!entry.is_directory(ec))
                continue;
            std::string name = entry.path().filename().string();
            bool dup = false;
            for (const auto &existing : list.saveNames) {
                if (existing == name) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                list.labels.push_back(name + " (Pack)");
                list.saveNames.push_back(name);
            }
        }
    }

    std::string savedText = LoadLangKey("TextLanguage");
    std::string savedVoice = LoadLangKey("VoiceLanguage");

    list.textIdx = 0; /* Default highlight: Português Brasileiro if unset, or saved choice */
    if (!savedText.empty()) {
        for (size_t i = 0; i < list.saveNames.size(); ++i) {
            if (SDL_strcasecmp(list.saveNames[i].c_str(), savedText.c_str()) == 0) {
                list.textIdx = static_cast<int>(i);
                break;
            }
        }
    }

    list.voiceIdx = 0; /* 0 = Same as text */
    if (!savedVoice.empty()) {
        for (size_t i = 0; i < list.saveNames.size(); ++i) {
            if (SDL_strcasecmp(list.saveNames[i].c_str(), savedVoice.c_str()) == 0) {
                list.voiceIdx = static_cast<int>(i) + 1;
                break;
            }
        }
    }
}

void PersistLanguageChoices(const LangChoiceList &list) {
    if (list.textIdx >= 0 && list.textIdx < static_cast<int>(list.saveNames.size())) {
        SaveLangKey("TextLanguage", list.saveNames[list.textIdx]);
    }
    if (list.voiceIdx <= 0 || list.voiceIdx > static_cast<int>(list.saveNames.size())) {
        SaveLangKey("VoiceLanguage", ""); /* Same as text */
    } else {
        SaveLangKey("VoiceLanguage", list.saveNames[list.voiceIdx - 1]);
    }
}

struct FrontendState {
    std::string gameDataDir;
    std::string detectedDropPath;
    std::string lastImportedSource;
    bool canOfferDeleteSource = false;
    bool hasValidData = false;
    sdw::importer::ValidationReport validation;

    GameOptions opts{};
    LangChoiceList langs;
    int resPreset = 0; /* 0=Native, 1=1080p, 2=900p, 3=720p, 4=540p, 5=Custom% */
    int activeTab = 0;

    /* Async picker result */
    std::mutex pickMutex;
    bool hasPickedResult = false;
    std::string pickedPath;

    /* Async import worker */
    sdw::importer::ImportJob importJob;
    std::thread importThread;
    bool importRunning = false;
    std::string statusBanner;
    bool statusIsError = false;

    /* Connected physical gamepad info */
    std::string controllerName;
};

void StartImport(FrontendState &st, const std::string &srcPath) {
    if (st.importRunning)
        return;
    if (st.importThread.joinable())
        st.importThread.join();

    st.statusBanner.clear();
    st.statusIsError = false;
    st.canOfferDeleteSource = false;
    st.lastImportedSource = srcPath;

    st.importJob.sourcePath = srcPath;
    st.importJob.outputDir = st.gameDataDir;
    st.importJob.cancelRequested.store(false);
    st.importJob.phase.store(sdw::importer::ImportPhase::Inspecting);
    st.importJob.progress.store(0.0f);

    st.importRunning = true;
    st.importThread = std::thread([&st]() {
        sdw::importer::Import_Run(st.importJob);
    });
}

void PollImportCompletion(FrontendState &st) {
    if (!st.importRunning)
        return;
    if (!st.importJob.Finished())
        return;

    if (st.importThread.joinable())
        st.importThread.join();
    st.importRunning = false;
    iOS_ReleasePickedSource();

    auto phase = st.importJob.phase.load();
    if (phase == sdw::importer::ImportPhase::Done) {
        st.validation = sdw::importer::Import_Validate(st.gameDataDir);
        st.hasValidData = st.validation.valid;
        st.statusBanner = st.validation.summary;
        st.statusIsError = !st.hasValidData;
        st.canOfferDeleteSource = iOS_IsInsideDocuments(st.lastImportedSource.c_str()) != 0;
        SDL_strlcpy(st.opts.exeDir, st.gameDataDir.c_str(), sizeof(st.opts.exeDir));
        Options_Save(&st.opts);
        LoadLanguageChoices(st.langs, st.gameDataDir);
        /* Persist default PT-BR if user hasn't chosen a language yet */
        if (LoadLangKey("TextLanguage").empty()) {
            PersistLanguageChoices(st.langs);
        }
    } else if (phase == sdw::importer::ImportPhase::Cancelled) {
        st.statusBanner = "Import cancelled.";
        st.statusIsError = false;
    } else {
        st.statusBanner = st.importJob.Error();
        st.statusIsError = true;
    }
}

void OnFilePicked(const char *pathOrNull, void *userdata) {
    auto *st = static_cast<FrontendState *>(userdata);
    std::lock_guard<std::mutex> lk(st->pickMutex);
    st->pickedPath = pathOrNull ? pathOrNull : "";
    st->hasPickedResult = true;
}

void RefreshControllerName(FrontendState &st) {
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    if (ids && count > 0) {
        const char *name = SDL_GetGamepadNameForID(ids[0]);
        st.controllerName = name ? name : "Game Controller";
    } else {
        st.controllerName.clear();
    }
    SDL_free(ids);
}

void ApplyResolutionToOptions(FrontendState &st) {
    int nativeW = 1920, nativeH = 1080;
    iOS_GetScreenPixels(&nativeW, &nativeH);

    if (st.opts.aspect43) {
        /* Classic 4:3 centered with black sidebars */
        int h = nativeH;
        int w = (h * 4) / 3;
        if (w > nativeW) {
            w = nativeW;
            h = (w * 3) / 4;
        }
        st.opts.width = w;
        st.opts.height = h;
    } else {
        /* Widescreen Hor+ filling the entire iPhone/iPad screen */
        st.opts.width = nativeW;
        st.opts.height = nativeH;
    }

    static const int kPresetHeights[] = {0, 1080, 900, 720, 540};
    if (st.resPreset >= 1 && st.resPreset <= 4 && st.opts.height > 0) {
        int pct = (kPresetHeights[st.resPreset] * 100 + st.opts.height / 2) / st.opts.height;
        if (pct < 25) pct = 25;
        if (pct > 200) pct = 200;
        st.opts.renderScale = pct;
    } else if (st.resPreset == 0) {
        st.opts.renderScale = 100;
    }

    SDL_strlcpy(st.opts.renderer, "metal", sizeof(st.opts.renderer));
    SDL_strlcpy(st.opts.exeDir, st.gameDataDir.c_str(), sizeof(st.opts.exeDir));
    st.opts.fullscreen = 1;
    st.opts.controller = 0;
}

SDL_Texture *LoadBannerTexture(SDL_Renderer *renderer, int &outW, int &outH) {
    SDL_IOStream *io = SDL_IOFromConstMem(g_sdwBannerPng, sizeof(g_sdwBannerPng));
    if (!io)
        return nullptr;
    SDL_Surface *surf = SDL_LoadPNG_IO(io, true);
    if (!surf)
        return nullptr;
    outW = surf->w;
    outH = surf->h;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surf);
    SDL_DestroySurface(surf);
    return tex;
}

void ApplyModernStyle(float uiScale) {
    ImGuiStyle &style = ImGui::GetStyle();
    style = ImGuiStyle();
    ImGui::StyleColorsDark(&style);
    style.WindowRounding = 10.0f;
    style.FrameRounding = 8.0f;
    style.GrabRounding = 8.0f;
    style.TabRounding = 8.0f;
    style.FramePadding = ImVec2(12.0f, 9.0f);
    style.ItemSpacing = ImVec2(10.0f, 10.0f);
    style.ScrollbarSize = 18.0f;
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.08f, 0.09f, 0.12f, 1.0f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.18f, 0.34f, 0.56f, 0.85f);
    style.Colors[ImGuiCol_Button] = ImVec4(0.20f, 0.36f, 0.58f, 1.0f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.26f, 0.45f, 0.70f, 1.0f);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.15f, 0.28f, 0.48f, 1.0f);
    style.ScaleAllSizes(uiScale);
}

/* Returns true when the user pressed Play; false if the app should exit. */
bool RunFrontendLoop(FrontendState &st) {
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        SDL_Log("iOS Frontend: SDL_Init failed: %s", SDL_GetError());
        return false;
    }

    int scrW = 1920, scrH = 1080;
    iOS_GetScreenPixels(&scrW, &scrH);

    SDL_Window *window = SDL_CreateWindow("Sheep Raider", scrW, scrH,
                                          SDL_WINDOW_FULLSCREEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        SDL_Log("iOS Frontend: SDL_CreateWindow failed: %s", SDL_GetError());
        SDL_Quit();
        return false;
    }

    SDL_Renderer *renderer = SDL_CreateRenderer(window, "metal");
    if (!renderer)
        renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer) {
        SDL_Log("iOS Frontend: SDL_CreateRenderer failed: %s", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return false;
    }
    SDL_SetRenderVSync(renderer, 1);

    int bannerW = 0, bannerH = 0;
    SDL_Texture *bannerTex = LoadBannerTexture(renderer, bannerW, bannerH);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_IsTouchScreen;
    io.IniFilename = nullptr;

    float density = SDL_GetWindowDisplayScale(window);
    if (density < 1.0f) density = 1.0f;
    int winW = 0, winH = 0;
    SDL_GetWindowSize(window, &winW, &winH);
    float uiScale = (winH >= 700) ? 1.15f : 1.0f; /* iPad vs iPhone in logical points */

    /* Rasterize embedded Roboto-Medium at physical pixel density so Retina text stays crisp */
    ImFontConfig fontCfg;
    fontCfg.FontDataOwnedByAtlas = false;
    static const ImWchar kLatinRanges[] = {0x0020, 0x00FF, 0};
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char *>(g_sdwLauncherFont),
                                   static_cast<int>(sizeof(g_sdwLauncherFont)),
                                   17.0f * uiScale * density, &fontCfg, kLatinRanges);
    io.FontGlobalScale = 1.0f / density;
    ApplyModernStyle(uiScale);

    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);

    bool launchGame = false;
    bool running = true;
    bool inBackground = false;

    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            /* Ensure fast taps on iOS always update ImGui cursor position before button down/up */
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                io.AddMouseSourceEvent(e.button.which == SDL_TOUCH_MOUSEID ? ImGuiMouseSource_TouchScreen
                                                                           : ImGuiMouseSource_Mouse);
                io.AddMousePosEvent(e.button.x, e.button.y);
            }
            ImGui_ImplSDL3_ProcessEvent(&e);
            if (e.type == SDL_EVENT_QUIT) {
                running = false;
            } else if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND ||
                       e.type == SDL_EVENT_DID_ENTER_BACKGROUND) {
                inBackground = true;
            } else if (e.type == SDL_EVENT_WILL_ENTER_FOREGROUND ||
                       e.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
                inBackground = false;
                iOS_ReactivateAudioSession();
                char dropped[1024];
                if (iOS_ScanDocumentsForSource(dropped, sizeof(dropped)))
                    st.detectedDropPath = dropped;
                else
                    st.detectedDropPath.clear();
            } else if (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED) {
                RefreshControllerName(st);
            }
        }

        /* Check async file picker result */
        {
            std::lock_guard<std::mutex> lk(st.pickMutex);
            if (st.hasPickedResult) {
                st.hasPickedResult = false;
                if (!st.pickedPath.empty()) {
                    StartImport(st, st.pickedPath);
                }
            }
        }

        PollImportCompletion(st);

        if (inBackground) {
            SDL_Delay(50);
            continue;
        }

        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();

        float insL = 0, insR = 0, insT = 0, insB = 0;
        iOS_GetSafeInsets(&insL, &insR, &insT, &insB);
        ImVec2 disp = io.DisplaySize;
        float padL = disp.x * insL + 12.0f;
        float padR = disp.x * insR + 12.0f;
        float padT = disp.y * insT + 8.0f;
        float padB = disp.y * insB + 8.0f;

        ImGui::SetNextWindowPos(ImVec2(padL, padT));
        ImGui::SetNextWindowSize(ImVec2(disp.x - padL - padR, disp.y - padT - padB));
        ImGui::Begin("SheepRaiderMain", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse);

        /* Top header row: banner + Play button */
        if (bannerTex && bannerW > 0 && bannerH > 0) {
            float bh = 58.0f * uiScale;
            float bw = bh * (float)bannerW / (float)bannerH;
            ImGui::Image((ImTextureID)bannerTex, ImVec2(bw, bh));
            ImGui::SameLine();
        }
        ImGui::BeginGroup();
        ImGui::Text("Sheep, Dog 'n' Wolf: Rewooled (iOS)");
        if (!st.controllerName.empty()) {
            ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.55f, 1.0f), "Controller: %s", st.controllerName.c_str());
        } else {
            ImGui::TextDisabled("Touch Gamepad active (connect MFi / PlayStation / Xbox anytime)");
        }
        ImGui::EndGroup();

        if (st.hasValidData && !st.importRunning) {
            float playW = 160.0f * uiScale;
            float playH = 52.0f * uiScale;
            ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - playW);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.58f, 0.28f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.20f, 0.70f, 0.34f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.12f, 0.48f, 0.22f, 1.0f));
            if (ImGui::Button("PLAY / JOGAR", ImVec2(playW, playH))) {
                ApplyResolutionToOptions(st);
                Options_Save(&st.opts);
                PersistLanguageChoices(st.langs);
                launchGame = true;
                running = false;
            }
            ImGui::PopStyleColor(3);
        }

        ImGui::Separator();

        if (!st.statusBanner.empty()) {
            ImVec4 col = st.statusIsError ? ImVec4(1.0f, 0.42f, 0.38f, 1.0f)
                                          : ImVec4(0.40f, 0.92f, 0.58f, 1.0f);
            ImGui::TextColored(col, "%s", st.statusBanner.c_str());
            if (st.canOfferDeleteSource && !st.lastImportedSource.empty()) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Delete source file to free space")) {
                    std::error_code ec;
                    fs::remove_all(st.lastImportedSource, ec);
                    st.canOfferDeleteSource = false;
                    st.detectedDropPath.clear();
                    st.statusBanner = "Source file removed.";
                }
            }
            ImGui::Separator();
        }

        /* Active import progress view */
        if (st.importRunning) {
            auto ph = st.importJob.phase.load();
            const char *phaseText = "Inspecting...";
            if (ph == sdw::importer::ImportPhase::UnpackingZip) phaseText = "Unpacking ZIP archive...";
            else if (ph == sdw::importer::ImportPhase::ExtractingData) phaseText = "Extracting game data (verifying CRC32)...";
            else if (ph == sdw::importer::ImportPhase::Validating) phaseText = "Validating game files...";
            else if (ph == sdw::importer::ImportPhase::Finalizing) phaseText = "Finalizing...";

            ImGui::Text("%s", phaseText);
            float prog = st.importJob.progress.load();
            char ov[32];
            SDL_snprintf(ov, sizeof(ov), "%.0f%%", prog * 100.0f);
            ImGui::ProgressBar(prog, ImVec2(-1, 28.0f * uiScale), ov);
            int done = st.importJob.filesDone.load();
            int total = st.importJob.filesTotal.load();
            std::string cur = st.importJob.CurrentItem();
            if (total > 0)
                ImGui::TextDisabled("%d / %d files  %s", done, total, cur.c_str());
            else if (!cur.empty())
                ImGui::TextDisabled("%s", cur.c_str());

            ImGui::Spacing();
            if (ImGui::Button("Cancel / Cancelar", ImVec2(180.0f * uiScale, 42.0f * uiScale))) {
                st.importJob.cancelRequested.store(true);
            }
        } else if (!st.hasValidData) {
            /* First-run Setup / Import screen */
            ImGui::Spacing();
            ImGui::TextWrapped(
                "Import your PC copy of Sheep, Dog 'n' Wolf (Sheep Raider) to play natively on Metal.\n"
                "Supported formats: .zip, .mdf/.mds, .iso, .bin/.cue, setup.exe, or an installed PC folder.");
            ImGui::Spacing();

            if (!st.detectedDropPath.empty()) {
                std::string fname = fs::path(st.detectedDropPath).filename().string();
                std::string btnLabel = "Import detected file: " + fname;
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.58f, 0.28f, 1.0f));
                if (ImGui::Button(btnLabel.c_str(), ImVec2(-1, 48.0f * uiScale))) {
                    StartImport(st, st.detectedDropPath);
                }
                ImGui::PopStyleColor();
                ImGui::Spacing();
            }

            float halfW = (ImGui::GetContentRegionAvail().x - 12.0f) * 0.5f;
            if (ImGui::Button("Select Game File (.zip / .mdf / .iso)", ImVec2(halfW, 48.0f * uiScale))) {
                iOS_PickGameSource(0, OnFilePicked, &st);
            }
            ImGui::SameLine();
            if (ImGui::Button("Select Installed Folder", ImVec2(halfW, 48.0f * uiScale))) {
                iOS_PickGameSource(1, OnFilePicked, &st);
            }

            ImGui::Spacing();
            ImGui::TextDisabled(
                "Tip: You can also copy your .zip or .mdf directly into 'On My iPhone -> Sheep Raider' in the Files app.");
        } else if (ImGui::BeginTabBar("SettingsTabs")) {
            /* Tab 1: Video & Resolution */
            if (ImGui::BeginTabItem("Video / Gr\xC3\xA1" "ficos")) {
                static const char *kResLabels[] = {
                    "Native (100%)", "1080p", "900p", "720p", "540p", "Custom Scale %"
                };
                ImGui::Combo("Resolution / Resolu\xC3\xA7\xC3\xA3o", &st.resPreset, kResLabels, 6);
                if (st.resPreset == 5) {
                    ImGui::SliderInt("Render Scale %", &st.opts.renderScale, 25, 200, "%d%%");
                }

                static const char *kAspectLabels[] = {"Widescreen Hor+ (Full Screen)", "Classic 4:3 (Pillarboxed)"};
                ImGui::Combo("Aspect Ratio / Propor\xC3\xA7\xC3\xA3o", &st.opts.aspect43, kAspectLabels, 2);

                static const int kFpsVals[] = {30, 60, 120};
                static const char *kFpsLabels[] = {"30 FPS (Battery)", "60 FPS (Smooth)", "120 FPS (ProMotion)"};
                int fpsIdx = (st.opts.fpsLimit <= 30) ? 0 : (st.opts.fpsLimit <= 60 ? 1 : 2);
                if (ImGui::Combo("FPS Limit", &fpsIdx, kFpsLabels, 3)) {
                    st.opts.fpsLimit = kFpsVals[fpsIdx];
                }

                static const int kMsaaVals[] = {0, 2, 4, 8};
                static const char *kMsaaLabels[] = {"Off", "2x MSAA", "4x MSAA", "8x MSAA"};
                int msaaIdx = 0;
                for (int i = 0; i < 4; ++i)
                    if (st.opts.msaa == kMsaaVals[i]) msaaIdx = i;
                if (ImGui::Combo("Anti-Aliasing (MSAA)", &msaaIdx, kMsaaLabels, 4)) {
                    st.opts.msaa = kMsaaVals[msaaIdx];
                }

                bool vsync = st.opts.vsync != 0;
                if (ImGui::Checkbox("V-Sync", &vsync))
                    st.opts.vsync = vsync ? 1 : 0;

                bool safe = st.opts.safeArea != 0;
                if (ImGui::Checkbox("Respect Safe Area (Notch / Dynamic Island)", &safe))
                    st.opts.safeArea = safe ? 1 : 0;

                ImGui::EndTabItem();
            }

            /* Tab 2: Language (independent of iOS system language!) */
            if (ImGui::BeginTabItem("Language / Idioma")) {
                ImGui::TextWrapped(
                    "Choose the game's text and voice language independently of your iPhone/iPad language. "
                    "You can also switch anytime in-game (Pause -> Rewooled Settings or the Language Wheel).");
                ImGui::Spacing();

                std::vector<const char *> textPtrs;
                textPtrs.reserve(st.langs.labels.size());
                for (const auto &l : st.langs.labels)
                    textPtrs.push_back(l.c_str());

                if (!textPtrs.empty()) {
                    if (ImGui::Combo("Text Language / Idioma do Texto", &st.langs.textIdx,
                                     textPtrs.data(), static_cast<int>(textPtrs.size()))) {
                        PersistLanguageChoices(st.langs);
                    }
                }

                std::vector<const char *> voicePtrs;
                voicePtrs.push_back("Same as text / Mesmo que o texto");
                for (const auto &l : st.langs.labels)
                    voicePtrs.push_back(l.c_str());

                if (ImGui::Combo("Voice Language / Dublagem", &st.langs.voiceIdx,
                                 voicePtrs.data(), static_cast<int>(voicePtrs.size()))) {
                    PersistLanguageChoices(st.langs);
                }

                ImGui::Spacing();
                ImGui::TextDisabled("Installed voices in GameData/Voices:");
                std::string vlist;
                for (const auto &v : st.validation.voiceLanguages) {
                    if (!vlist.empty()) vlist += ", ";
                    vlist += v;
                }
                ImGui::Text("%s", vlist.empty() ? "(none detected)" : vlist.c_str());
                ImGui::EndTabItem();
            }

            /* Tab 3: Controllers & Touch */
            if (ImGui::BeginTabItem("Controls / Controles")) {
                if (!st.controllerName.empty()) {
                    ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.55f, 1.0f),
                                       "Physical controller connected: %s", st.controllerName.c_str());
                } else {
                    ImGui::TextDisabled("No physical controller detected. Pair a PlayStation, Xbox or MFi controller via Bluetooth.");
                }
                ImGui::Spacing();

                static const char *kTouchModes[] = {
                    "Auto (Hide when physical controller is connected)",
                    "Always Show Touch Overlay",
                    "Off (Physical controller only)"
                };
                ImGui::Combo("On-Screen Touch Gamepad", &st.opts.touchMode, kTouchModes, 3);
                ImGui::SliderInt("Touch Opacity / Opacidade", &st.opts.touchOpacity, 15, 100, "%d%%");
                ImGui::SliderInt("Touch Button Size / Tamanho", &st.opts.touchScale, 60, 140, "%d%%");
                ImGui::EndTabItem();
            }

            /* Tab 4: Files & Advanced */
            if (ImGui::BeginTabItem("Files / Arquivos")) {
                ImGui::Text("Game Data: %s", st.gameDataDir.c_str());
                ImGui::Text("Saves & Log: %s", Save_Dir());
                ImGui::TextDisabled("%s", st.validation.summary.c_str());
                ImGui::Spacing();

                if (ImGui::Button("Re-import from File (.zip / .mdf / .iso)")) {
                    iOS_PickGameSource(0, OnFilePicked, &st);
                }
                ImGui::SameLine();
                if (ImGui::Button("Re-import from Folder")) {
                    iOS_PickGameSource(1, OnFilePicked, &st);
                }

                ImGui::Spacing();
                ImGui::Separator();
                static const char *kStartLevels[] = {
                    "Title / Language Wheel (Default)", "Intro", "Hub (Time Machine)",
                    "Level 0 (Tutorial)", "Level 1", "Level 2", "Level 3", "Level 4", "Level 5",
                    "Level 6", "Level 7", "Level 8", "Level 9", "Level 10", "Level 11",
                    "Level 12", "Level 13", "Level 14", "Level 15", "Level 16", "Level 17"
                };
                int lvlIdx = 0;
                if (st.opts.startLevel == -2) lvlIdx = 1;
                else if (st.opts.startLevel == -3) lvlIdx = 2;
                else if (st.opts.startLevel >= 0 && st.opts.startLevel <= 17) lvlIdx = 3 + st.opts.startLevel;
                if (ImGui::Combo("Start Scene / Fase Inicial", &lvlIdx, kStartLevels, 21)) {
                    if (lvlIdx == 0) st.opts.startLevel = -1;
                    else if (lvlIdx == 1) st.opts.startLevel = -2;
                    else if (lvlIdx == 2) st.opts.startLevel = -3;
                    else st.opts.startLevel = lvlIdx - 3;
                }

                ImGui::Spacing();
                if (ImGui::CollapsingHeader("Credits & Licenses")) {
                    std::string cred(reinterpret_cast<const char *>(g_sdwCreditsTxt), sizeof(g_sdwCreditsTxt));
                    ImGui::TextWrapped("%s", cred.c_str());
                }
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }

        ImGui::End();

        ImGui::Render();
        SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
        SDL_SetRenderDrawColor(renderer, 18, 20, 26, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }

    if (st.importThread.joinable()) {
        st.importJob.cancelRequested.store(true);
        st.importThread.join();
    }
    iOS_ReleasePickedSource();

    if (bannerTex)
        SDL_DestroyTexture(bannerTex);
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    return launchGame;
}

} // namespace

extern "C" int iOS_RunApp(int argc, char **argv) {
    (void)argc;
    (void)argv;

    iOS_InitPlatform();

    char dataDir[1024];
    iOS_GetGameDataDir(dataDir, sizeof(dataDir));

    FrontendState st;
    st.gameDataDir = dataDir;

    Options_SetDefaults(&st.opts);
    Options_LoadSaved(&st.opts);
    SDL_strlcpy(st.opts.exeDir, dataDir, sizeof(st.opts.exeDir));

    st.validation = sdw::importer::Import_Validate(st.gameDataDir);
    st.hasValidData = st.validation.valid;

    char dropped[1024];
    if (iOS_ScanDocumentsForSource(dropped, sizeof(dropped)))
        st.detectedDropPath = dropped;

    LoadLanguageChoices(st.langs, st.gameDataDir);
    if (st.hasValidData && LoadLangKey("TextLanguage").empty()) {
        PersistLanguageChoices(st.langs);
    }

    /* Main app loop: front-end -> game -> back to front-end if the player exits to menu */
    while (true) {
        if (!RunFrontendLoop(st))
            break;

        /* Build argv from saved options and invoke Game_Main in-process */
        char argBuf[OPTIONS_MAX_ARGS][OPTIONS_ARG_SIZE];
        int nArgs = Options_ToArgs(&st.opts, argBuf, OPTIONS_MAX_ARGS);
        char *gameArgv[OPTIONS_MAX_ARGS + 2];
        char prog[] = "SheepRaider";
        gameArgv[0] = prog;
        for (int i = 0; i < nArgs; ++i)
            gameArgv[i + 1] = argBuf[i];
        gameArgv[nArgs + 1] = nullptr;

        int rc = Game_Main(nArgs + 1, gameArgv);
        SDL_Log("iOS_RunApp: Game_Main exited with %d", rc);
        /* Reload options/languages in case user changed them in-game (Pause -> Rewooled Settings) */
        Options_LoadSaved(&st.opts);
        LoadLanguageChoices(st.langs, st.gameDataDir);
    }

    return 0;
}
