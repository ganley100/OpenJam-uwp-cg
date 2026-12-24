// nbajam_ofe - ReXGlue Recompiled Project
//
// Customize your app by overriding virtual hooks from rex::ReXApp.

#pragma once

#include "win_compat.h"

#include <filesystem>
#include <system_error>

#include "mod_picker.h"
#include "null_page.h"
#include "unpack_container.h"
#include "mod_saves.h"
#include "mod_swap.h"
#include "watchdog.h"
#include "window_title.h"
#if NBAJAM_UWP
#include "thread_load.h"
#include "uwp_sampler.h"
#include "uwp_platform.h"
#endif
#if NBAJAM_IOS
#include "ios_platform.h"
#include "ios_touch.h"
#endif

#include <rex/cvar.h>
#include <rex/input/input_system.h>
#include <rex/logging.h>
#include <rex/rex_app.h>
#include <rex/system/flags.h>

class NbajamOfeApp : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  // The folder the executable is in, which in a staged game is the game
  // folder itself.
  static std::filesystem::path ExeDir() {
    wchar_t buf[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, buf, MAX_PATH)) {
      return {};
    }
    return std::filesystem::path(buf).parent_path();
  }

  static std::unique_ptr<rex::ui::WindowedApp> Create(
      rex::ui::WindowedAppContext& ctx) {
    // `--unpack <container>` gets the game out of an Xbox Live download and
    // stops. It is done here, before anything is set up, because there is no
    // game to start yet - that is the whole point of asking. See
    // src/unpack_container.cpp.
    NbaUnpackIfAsked();
#if NBAJAM_UWP
    // Found or unpacked now, before anything is set up, so a console with no
    // game on it gets told so instead of a splash screen that closes.
    NbaUwpKeepBackButton();
    if (NbaUwpGameRoot().empty()) {
      NbaUwpNoGame();
    }
#endif
#if NBAJAM_IOS
    // The same on the phone. The fingers are followed from here on, before
    // the window opens.
    if (NbaIosGameRoot().empty()) {
      NbaIosNoGame();
    }
    NbaTouchInstall();
#endif
    return std::unique_ptr<NbajamOfeApp>(new NbajamOfeApp(ctx, "nbajam_ofe",
        PPCImageConfig));
  }

  // Report the title as owned rather than as a trial.
  //
  // XBLA titles decide this from XamContentGetLicenseMask, where each bit is a
  // granted license and bit 0 conventionally means "purchased". ReXGlue returns
  // whatever the `license_mask` CVar holds, and that defaults to 0 - so every
  // recompiled XBLA title comes up in trial mode out of the box. NBA JAM does
  // exactly that: it has a whole `data/xenon/fe/bounce/screens/trial` tree and
  // gates content on this.
  //
  // The extracted package carries a LIVE signature with License 0 granting
  // bit 0, so 1 is what the real console reports for an owned copy.
  //
  // This only fills in a mask that is still zero. Both the config file and the
  // command line are applied in SetupEnvironment, before this hook runs in
  // SetupPresentation, so setting it unconditionally would silently override
  // whatever the user asked for. Guarding on zero keeps `--license_mask=3` and
  // friends working.
  //
  // The one thing it cannot preserve is an explicit `--license_mask=0`, which
  // is indistinguishable from the default. To play the trial, under
  // `data/xenon/fe/bounce/screens/trial`, pass `--trial` instead.
  void OnPreSetup(rex::RuntimeConfig& config) override {
    // First thing of all, and before the guest's memory is mapped: if this
    // process is a mod swap, the one it replaced may still be holding the
    // address that memory has to go at. See src/mod_swap.cpp.
    NbaModSwapWaitForPredecessor();
    // A staged game is a folder you can double-click into, so the flags that
    // are mandatory for this title are supplied when nothing else did. Only
    // when still unset: the config file and the command line are both applied
    // before this runs, so anything asked for stays asked for.
#if NBAJAM_IOS
    // The controller on the screen comes first; see src/ios_touch.cpp.
    config.input_factory = [](bool tool_mode) -> std::unique_ptr<rex::system::IInputSystem> {
      return NbaTouchInputSystem(tool_mode);
    };
#endif
    if (config.gpu_plugin.empty()) {
      config.gpu_plugin = "xenos";      // otherwise the window is black
    }
    if (NbaTrial()) {
      // Take "bought" away and nothing else: a trial is never a way in.
      REXCVAR_SET(license_mask, REXCVAR_GET(license_mask) & ~1u);
    } else if (REXCVAR_GET(license_mask) == 0u) {
      REXCVAR_SET(license_mask, 1u);
    }
    // Windowed unless someone asks for otherwise. The runtime starts
    // fullscreen by default, and the game then asks for its own video mode a
    // moment later, so a plain double-click filled the screen and then
    // dropped into a window - which is both startling and not what this port
    // is for.
    //
    // On the Xbox there is no desktop to be a window on, so the reverse.
    if (!rex::cvar::HasNonDefaultValue("fullscreen")) {
#if NBAJAM_UWP || NBAJAM_IOS
      REXCVAR_SET(fullscreen, true);
#else
      REXCVAR_SET(fullscreen, false);
#endif
    }
    // Stated at boot because the game does not query the mask until well into
    // the front end, so the log is the only way to confirm it without playing.
    REXLOG_INFO("license_mask = {} ({})", REXCVAR_GET(license_mask),
                REXCVAR_GET(license_mask) & 1u ? "full version" : "TRIAL");
    rex::ReXApp::OnPreSetup(config);
  }

  // Each mod keeps its own saves; see src/mod_saves.cpp for why sharing them
  // would be worse than it sounds. Here rather than anywhere else because this
  // runs after both the defaults and the command line have been read and
  // before anything opens a save, so it covers however the game was started.
  void OnConfigurePaths(rex::PathConfig& paths) override {
    // The executable sits in the game folder, so with nothing said it plays
    // what is beside it. That is what makes a staged game a folder rather
    // than a command line, and what lets a mod be reached by pointing the
    // same executable at mods\<name> instead.
    const std::filesystem::path home = ExeDir();
#if NBAJAM_UWP
    // The package is only the program; the game is in the app's storage.
    if (paths.game_data_root.empty()) {
      paths.game_data_root = NbaUwpGameRoot();
    }
#endif
#if NBAJAM_IOS
    if (paths.game_data_root.empty()) {
      paths.game_data_root = NbaIosGameRoot();
    }
#endif
    if (paths.game_data_root.empty() && !home.empty()) {
      paths.game_data_root = home;
    }
    std::error_code ec;
    if (paths.metadata_root.empty() && !home.empty() &&
        std::filesystem::exists(home / "metadata", ec)) {
      paths.metadata_root = home / "metadata";
    }
    // On the console this game is patched by a title update, and it looks
    // for one: every data folder it opens, it asks `UPDATE:` for first, and
    // falls back to the disc. Three hundred and fifty times a run, to a
    // device this port never mounted. The roster that came with that update -
    // the 2012 rookies - is what the published mods are built on top of, so
    // without it their teams name players the game has never heard of.
    //
    // An `update` folder beside the game is mounted as that device, so the
    // game finds the update through its own path rather than anything of
    // ours. Nothing there means nothing mounted, exactly as before.
    if (paths.update_data_root.empty() && !paths.game_data_root.empty() &&
        std::filesystem::exists(paths.game_data_root / "update", ec)) {
      paths.update_data_root = paths.game_data_root / "update";
      REXLOG_INFO("update: patching the game from {}",
                  paths.update_data_root.string());
    }
    paths.user_data_root =
        NbaSaveRootFor(paths.user_data_root, paths.game_data_root);
#if NBAJAM_UWP
    // A package is installed read-only, so saves go to the app's own storage.
    // Each mod is an app of its own on the console, so this is already one
    // folder per mod without saves.path having to say so.
    if (const std::filesystem::path local = NbaUwpLocalState(); !local.empty()) {
      paths.user_data_root = local / "saves";
      // NBA JAM UWP: each game picked at start keeps saves of its own.
      if (const std::string choice = NbaUwpChoice(); !choice.empty()) {
        paths.user_data_root = local / "saves" / choice;
      }
      // A settings file put in LocalState is read in place of the
      // package's own, for trying a setting without a new build. Nothing is
      // copied there: with none, the package's settings stand.
      const std::filesystem::path mine = local / paths.config_path.filename();
      std::error_code cec;
      if (std::filesystem::exists(mine, cec)) {
        paths.config_path = mine;
      }
    }
#endif
#if NBAJAM_IOS
    if (const std::filesystem::path docs = NbaIosDocuments(); !docs.empty()) {
      paths.user_data_root = docs / "saves";
    }
#endif
    // The trial and the full game never share a save.
    if (NbaTrial() && !paths.user_data_root.empty()) {
      paths.user_data_root /= "trial";
      std::filesystem::create_directories(paths.user_data_root, ec);
    }
    // And this is the only place that knows which root won, which is what a
    // swap needs to find the list of mods and its place in it.
    NbaModSwapUseRoot(paths.game_data_root);
    rex::ReXApp::OnConfigurePaths(paths);
  }

  // The window is named after the executable unless something says otherwise.
  void OnPostSetup() override {
    // The guest's memory exists by now, and address zero is the one part of
    // it the console left unmapped. See src/null_page.cpp for why this port
    // maps it.
    NbaMapNullPage();
#if NBAJAM_UWP
    // fps.txt says which threads are busiest; see src/thread_load.cpp.
    NbaThreadLoadUse(runtime());
    // profile.txt says which of the game's functions use that time; see
    // src/uwp_sampler.cpp.
    NbaSamplerStart(runtime());
    NbaUwpFastTimer();
#endif
    // A game that stops dead says nothing about why on its own.
    NbaStartWatchdog();
    // The chooser reads the controller itself and needs to be able to hold
    // the game's own input still while it does; see src/mod_picker.cpp.
    NbaModPickerUseInput(
        static_cast<rex::input::InputSystem*>(runtime()->input_system()));
    // Said here rather than where it is decided, because paths are resolved
    // before logging exists.
    REXLOG_INFO("saves: {}{}", user_data_root().string(),
                NbaSavePath(game_data_root()).empty()
                    ? " (shared; this root names no mod)" : "");
    if (window()) {
      window()->SetTitle(NbaWindowTitle());
      // A swap replaces the process, and a new process starts behind the one
      // it replaced unless it is told otherwise. See src/mod_swap.cpp.
      NbaModSwapTakeForeground(window()->GetNativeWindowHandle());
      NbaWatchdogWatchWindow(window()->GetNativeWindowHandle());
    }
    rex::ReXApp::OnPostSetup();
  }

  // The mod list is drawn in the game's own typefaces, which tools/dlc.py
  // unpacks out of the front end's font archive into a folder beside the
  // executable. Here because the atlas is built once, before any dialog.
  void OnConfigureFonts(ImFontAtlas* atlas) override {
    NbaModPickerFonts(atlas);
    rex::ReXApp::OnConfigureFonts(atlas);
  }

  // And from here on it carries the frame rate; see src/window_title.cpp for
  // why the count is taken from ImGui rather than from the game.
  void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {
    NbaTrackFrameRateInTitle(drawer, window());
#if NBAJAM_UWP
    // On the console only while the main menu is up: any dialog keeps the
    // screen repainted at full rate, which costs a match frames
    // (src/window_title.cpp).
    NbaModPickerCreateOnMainMenu(drawer, [this](std::function<void()> f) {
      app_context().CallInUIThread(std::move(f));
    });
#else
    NbaModPickerCreate(drawer);
#endif
#if NBAJAM_IOS
    NbaTouchCreate(drawer);
#endif
    NbaWatchdogCreate(drawer);
    rex::ReXApp::OnCreateDialogs(drawer);
  }
};
