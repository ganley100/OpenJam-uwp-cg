// NBA JAM: On Fire Edition - what the Xbox build does instead
//
// Built in place of mod_swap.cpp and watchdog.cpp when NBAJAM_UWP is on. See
// XBOX.md for the build as a whole.
//
// On a PC, choosing a mod relaunches this executable against that mod's game
// root, and the watchdog's way out of a stopped game is the same relaunch.
// A UWP app cannot start a process, its own included. What it can do is ask
// the system to restart it: so in NBA JAM UWP the main menu's mod list
// (src/mod_picker.cpp) lists the plain game and each mod in its mods folder,
// and choosing one writes the choice down and restarts the app into it.

// The watchdog walks other threads' stacks with DbgHelp and offers a restart,
// and neither is available to an app. A game that stops on the console is
// closed from the console's own menu, which is what that menu is for.

#include "mod_swap.h"
#include "ps3_mod.h"
#include "unpack_container.h"
#include "uwp_fromapp.h"
#include "uwp_platform.h"
#include "watchdog.h"

#include <windows.h>
#include <fileapifromapp.h>

#include <fstream>
#include <iterator>
#include <string>

#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Popups.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cwctype>
#include <cstring>
#include <vector>

#include <rex/logging.h>

#if WINAPI_FAMILY == WINAPI_FAMILY_APP
extern "C" __declspec(dllimport) BOOL WINAPI GetModuleHandleExW(DWORD flags, LPCWSTR name,
                                                                HMODULE* module);
#endif
#ifndef GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 0x00000002
#endif

std::filesystem::path NbaUwpLocalState() {
  try {
    return std::filesystem::path(std::wstring(
        winrt::Windows::Storage::ApplicationData::Current()
            .LocalFolder()
            .Path()));
  } catch (const winrt::hresult_error&) {
    return {};
  }
}

namespace {

// Which of the three apps this is, from its package name: "" for the base
// game, or the mod's name ("2020s", "Legends"), the part after the last dot
// of OpenJam.NBAJamOFE.<mod>.
std::string Variant() {
  try {
    const std::wstring name(
        winrt::Windows::ApplicationModel::Package::Current().Id().Name());
    const std::wstring base = L"OpenJam.NBAJamOFE";
    if (name.size() > base.size() + 1 && name.compare(0, base.size(), base) == 0) {
      std::string out;
      for (wchar_t ch : name.substr(base.size() + 1)) out += char(ch);
      return out;
    }
  } catch (...) {
  }
  return {};
}

}  // namespace

std::string NbaUwpVariant() {
  static const std::string variant = Variant();
  return variant;
}

namespace {

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Outside the app's own storage
//
// A USB drive and the console's Development Files folder are reached with
// broadFileSystemAccess (AppxManifest.xml). Every file call in the process is
// routed through the FromApp versions that allow it (src/uwp_fromapp.cpp), so
// the game is unpacked, modded and played where it is - D: has the room, and
// the app's own storage does not. Only saves and logs stay in LocalState.

struct XEntry {
  std::wstring name;
  bool dir;
};

std::vector<XEntry> XList(const fs::path& dir) {
  std::vector<XEntry> out;
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileExFromAppW((dir / L"*").c_str(), FindExInfoBasic, &fd,
                                     FindExSearchNameMatch, nullptr, 0);
  if (h == INVALID_HANDLE_VALUE) return out;
  do {
    const std::wstring name = fd.cFileName;
    if (name == L"." || name == L"..") continue;
    out.push_back({name, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0});
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return out;
}

bool XIsDir(const fs::path& p) {
  WIN32_FILE_ATTRIBUTE_DATA d{};
  return GetFileAttributesExFromAppW(p.c_str(), GetFileExInfoStandard, &d) &&
         (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring LowerW(std::wstring s) {
  for (wchar_t& c : s) c = wchar_t(towlower(c));
  return s;
}

// Whether a folder name is meant for this app: the exact name, or near it -
// "NBA Jam 2020", "nbajam-legends" - since a name typed in a browser is easy
// to get a character off. The base game's folder is one with "jam" in it and
// no mod's name.
bool NameFits(const std::wstring& folder, const std::string& variant) {
  const std::wstring f = LowerW(folder);
  if (f.find(L"jam") == std::wstring::npos) return false;
  const bool is_2020 = f.find(L"2020") != std::wstring::npos;
  const bool is_legends = f.find(L"legend") != std::wstring::npos;
  const bool is_uwp = f.find(L"uwp") != std::wstring::npos;
  if (variant.empty()) return !is_2020 && !is_legends && !is_uwp;
  if (variant == "2020s") return is_2020;
  if (variant == "Legends") return is_legends;
  if (variant == "UWP") return is_uwp;
  return false;
}

// The folders looked in, in order: D:\DevelopmentFiles, then each drive's
// root (a USB drive).
std::vector<fs::path> ExternalRoots() {
  std::vector<fs::path> roots = {L"D:\\DevelopmentFiles"};
  for (wchar_t d = L'E'; d <= L'Z'; ++d) roots.push_back(std::wstring(1, d) + L":\\");
  return roots;
}

// The folder this app's game is in on a USB drive or in Development Files,
// or nothing: the exact name first, anywhere, then a near one.
fs::path ExternalFolder(const std::wstring& name, const std::string& variant) {
  for (const fs::path& root : ExternalRoots()) {
    if (XIsDir(root / name)) return root / name;
  }
  for (const fs::path& root : ExternalRoots()) {
    for (const XEntry& e : XList(root)) {
      if (e.dir && NameFits(e.name, variant)) return root / e.name;
    }
  }
  return {};
}

// What is in Development Files, for status.txt when nothing fits.
std::string DevelopmentFilesListing() {
  std::string out;
  for (const XEntry& e : XList(L"D:\\DevelopmentFiles")) {
    if (e.dir) out += "  " + fs::path(e.name).string() + "\\\n";
  }
  return out.empty() ? "  (nothing, or not readable)\n" : out;
}

std::wstring FolderName(const std::string& variant) {
  return variant.empty() ? L"NBA JAM" : L"NBA JAM " + std::wstring(variant.begin(), variant.end());
}

// What a mod app was last given, so it is applied once: the names and sizes
// of the packages, or the opened mod folder.
std::string ModSignature(const std::vector<fs::path>& pkgs, bool folder) {
  // A line naming a converter revision can go first, so that a fix to the
  // converter applies every mod again; none has been needed yet.
  std::string sig;
  std::error_code ec;
  for (const auto& p : pkgs) {
    sig += p.filename().string() + " " + std::to_string(fs::file_size(p, ec)) + "\n";
  }
  if (folder) sig += "mod/\n";
  return sig;
}

std::string ReadText(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The unpacked game in a folder: the folder itself or its game\, or nothing.
fs::path GameIn(const fs::path& folder) {
  std::error_code ec;
  if (folder.empty()) return {};
  if (fs::exists(folder / "default.xex", ec)) return folder;
  if (fs::exists(folder / "game" / "default.xex", ec)) return folder / "game";
  return {};
}

// Unpacks the first source in `from` - an .ojpk, the Xbox Live download or a
// .iso - into `into`. Returns the file count (0 when there is none, -1 on
// failure), and says which in `what`.
int UnpackFrom(const fs::path& from, const fs::path& into, bool packs, std::string* what,
               std::ostream& status) {
  if (from.empty()) return 0;
  fs::path src;
  int n = 0;
  if (packs && !(src = NbaFindPack(from)).empty()) {
    *what = ".ojpk";
    status << "unpacking " << src.string() << " into " << into.string() << "\n";
    status.flush();
    n = NbaUnpackPack(src, into, status);
  } else if (!(src = NbaFindLiveContainer(from)).empty()) {
    *what = "container";
    status << "unpacking " << src.string() << " into " << into.string() << "\n";
    status.flush();
    n = NbaUnpackLiveContainer(src, into);
  } else if (!(src = NbaFindDiscImage(from)).empty()) {
    *what = ".iso";
    status << "unpacking " << src.string() << " into " << into.string() << "\n";
    status.flush();
    n = NbaUnpackDiscImage(src, into);
  } else {
    return 0;
  }
  std::error_code ec;
  if (n <= 0 || !fs::exists(into / "default.xex", ec)) {
    status << "unpacking failed (" << n << " file(s))\n";
    return -1;
  }
  status << n << " file(s) unpacked\n";
  return n;
}

// A mod already opened out of its packages, in `dir`: its mod\ folder, or
// the folder itself when it holds the mod's data\ or USRDIR\ (and is not a
// game of its own).
fs::path OpenedMod(const fs::path& dir) {
  std::error_code ec;
  if (dir.empty()) return {};
  if (fs::is_directory(dir / "mod", ec)) return dir / "mod";
  if (!fs::exists(dir / "default.xex", ec) &&
      (fs::is_directory(dir / "data", ec) || fs::is_directory(dir / "USRDIR", ec))) {
    return dir;
  }
  return {};
}

bool HasOpenedMod(const fs::path& dir) { return !OpenedMod(dir).empty(); }

// Gets a game ready to play in `work`: the game already there, or unpacked
// into work\game from what is in `work` (or, failing that, `shared`), and
// with the mod `variant` put on it once from `mod_dir` when variant is not
// empty. Returns the game's root, or nothing with the reason in status.
// The plain game, for a mod to be put on: each file hard-linked where the
// console allows it, so the mod's folder takes room only for what the mod
// changes, and copied where it does not. The mod is applied by replacing
// files, never writing into them (src/ps3_mod.cpp), so the plain game is
// left as it was.
struct LinkCount {
  int linked = 0, copied = 0;
  uintmax_t copied_mb = 0;
  bool failed = false;
};

LinkCount LinkTree(const fs::path& from, const fs::path& to) {
  LinkCount c;
  std::error_code ec;
  fs::create_directories(to, ec);
  for (auto it = fs::recursive_directory_iterator(from, ec);
       !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    std::error_code fec;
    const fs::path t = to / it->path().lexically_relative(from);
    if (it->is_directory(fec)) {
      fs::create_directories(t, fec);
      continue;
    }
    if (!it->is_regular_file(fec)) continue;
    fs::create_directories(t.parent_path(), fec);
    fs::remove(t, fec);
    fec.clear();
    fs::create_hard_link(it->path(), t, fec);
    if (!fec) {
      ++c.linked;
      continue;
    }
    fec.clear();
    fs::copy_file(it->path(), t, fs::copy_options::overwrite_existing, fec);
    if (fec) {
      c.failed = true;
      return c;
    }
    ++c.copied;
    c.copied_mb += it->file_size(fec) >> 20;
  }
  if (ec) c.failed = true;
  return c;
}

fs::path PrepareGame(const fs::path& work, const fs::path& shared, const fs::path& local,
                     bool direct, const std::string& variant, const fs::path& mod_dir,
                     std::ostream& status) {
  std::error_code ec;
  // The game: here already, or unpacked here.
  std::string what;
  const fs::path game = work / "game";
  const fs::path marker_name = "openjam_mod.txt", base_name = "openjam_unpacked.txt";
  // A mod applied by an earlier converter, or from other packages, is
  // taken off by starting again from the plain game - only in the game folder
  // this app unpacked itself, never in loose files someone put here.
  if (!variant.empty() && fs::exists(game / base_name, ec)) {
    const std::string had = ReadText(game / marker_name);
    const std::vector<fs::path> p = NbaFindPs3Pkgs(mod_dir);
    const bool f = HasOpenedMod(mod_dir);
    if (!had.empty() && (!p.empty() || f) && had != ModSignature(p, f)) {
      status << "the mod or the converter has changed since it was applied; starting again\n"
                "from the plain game\n";
      status.flush();
      fs::remove_all(game, ec);
    }
  }
  fs::path root = GameIn(work);
  if (root.empty() && direct && variant.empty()) {
    // The base app's earlier copy in LocalState still plays.
    root = GameIn(local);
  }
  if (root.empty()) {
    const int n = UnpackFrom(work, game, true, &what, status);
    if (n < 0) return {};
    if (n > 0) {
      root = game;
      if (what == ".ojpk") std::ofstream(game / marker_name) << "pack\n";
      else std::ofstream(game / base_name) << what << "\n";
    }
  }
  if (root.empty() && !shared.empty()) {
    // A mod app, from the plain game's folder.
    if (const fs::path from = GameIn(shared); !from.empty()) {
      status << "sharing the game in " << from.string() << " into " << game.string() << "\n";
      status.flush();
      const LinkCount c = LinkTree(from, game);
      status << c.linked << " file(s) shared with the plain game, " << c.copied
             << " copied (" << c.copied_mb << " MB)\n";
      fs::remove(game / marker_name, ec);
      if (c.failed || !fs::exists(game / "default.xex", ec)) {
        status << "copying it failed\n";
        return {};
      }
      fs::remove(game / base_name, ec);   // a link to the plain game's own
      std::ofstream(game / base_name) << "copied\n";
      root = game;
    } else {
      const int n = UnpackFrom(shared, game, false, &what, status);
      if (n < 0) return {};
      if (n > 0) {
        std::ofstream(game / base_name) << what << "\n";
        root = game;
      }
    }
  }
  if (root.empty()) {
    status << "No game yet. Put the game in a folder named "
           << fs::path(FolderName(variant)).string()
           << " in D:\\DevelopmentFiles or on a USB drive (or in this app's\n"
              "LocalState): the Xbox Live download (the 42-character file with no\n"
              "extension), a .iso, an .ojpk pack, or the unpacked game (default.xex\n"
              "and data). Then start the app again.\n";
    return {};
  }
  status << "game: " << root.string() << "\n";
  if (variant.empty()) return root;

  // The mod.
  const fs::path marker = root / marker_name;
  const std::vector<fs::path> pkgs = NbaFindPs3Pkgs(mod_dir);
  const fs::path folder = OpenedMod(mod_dir);
  if (pkgs.empty() && folder.empty()) {
    if (fs::exists(root / base_name, ec) && !fs::exists(marker, ec)) {
      status << "No " << variant << " mod yet. Put the mod's PS3 .pkg file(s) in "
             << work.string() << ", then start the app again. The game is ready and stays.\n";
      return {};
    }
    if (!fs::exists(marker, ec)) status << "mod: none given; playing the files as they are\n";
    return root;
  }
  const std::string sig = ModSignature(pkgs, !folder.empty());
  if (ReadText(marker) == sig) {
    status << "mod: already applied\n";
    return root;
  }
  fs::path opened = folder;
  const fs::path scratch = work / "mod_ps3";
  if (opened.empty()) {
    fs::remove_all(scratch, ec);
    for (const fs::path& p : pkgs) {
      status << "opening " << p.string() << "\n";
      status.flush();
      if (NbaExtractPs3Pkg(p, scratch, status) < 0) {
        status << "could not open " << p.filename().string() << "\n";
        return {};
      }
    }
    opened = scratch;
  }
  status << "applying the " << variant << " mod to " << root.string() << "\n";
  status.flush();
  const int n = NbaApplyPs3Mod(opened, root, status);
  fs::remove_all(scratch, ec);
  if (n <= 0) {
    status << "the mod did not apply\n";
    return {};
  }
  std::ofstream(marker, std::ios::binary) << sig;
  status << "The mod is applied, and is applied again only when the .pkg file(s)\n"
            "change.\n";
  return root;
}

// ---------------------------------------------------------------------------
// NBA JAM UWP: one app, any number of mods
//
// Its folder (NBA JAM UWP, in Development Files or on a USB drive) holds the
// game, as any app's does, and a mods\ folder with one folder per mod - its
// PS3 .pkg file(s), or the mod already opened out. The app plays the one
// last chosen (the plain game the first time); each mod is made ready in its
// own folder, games\<mod>, and keeps its own saves. Choosing is done from the
// main menu's mod list (src/mod_picker.cpp), which writes the choice and
// restarts the app into it.

std::string g_uwp_choice;
fs::path g_uwp_own;
std::vector<std::string> g_uwp_names;

fs::path PrepareChosen(const fs::path& own, const fs::path& local, std::ostream& status) {
  std::error_code ec;
  if (own.empty() || !fs::is_directory(own, ec)) {
    status << "No NBA JAM UWP folder. Make one in D:\\DevelopmentFiles or on a USB drive,\n"
              "put the game in it and a mods folder beside the game, one folder per mod\n"
              "with its .pkg file(s), then start the app again.\n";
    return {};
  }
  std::vector<fs::path> names = {"Base game"};
  std::vector<fs::path> mods;
  for (const auto& e : fs::directory_iterator(own / "mods", ec)) {
    if (e.is_directory(ec)) mods.push_back(e.path().filename());
  }
  std::sort(mods.begin(), mods.end());
  names.insert(names.end(), mods.begin(), mods.end());
  status << names.size() - 1 << " mod(s) in " << (own / "mods").string() << "\n";

  // The last one chosen, if it is still there; the plain game otherwise.
  std::string last = ReadText(local / "uwp_choice.txt");
  while (!last.empty() && (last.back() == '\n' || last.back() == '\r')) last.pop_back();
  size_t pick = 0;
  for (size_t i = 0; i < names.size(); ++i) {
    if (names[i].string() == last) pick = i;
  }
  g_uwp_own = own;
  g_uwp_names.clear();
  for (const fs::path& n : names) g_uwp_names.push_back(n.string());
  g_uwp_choice = names[pick].string();
  std::ofstream(local / "uwp_choice.txt") << g_uwp_choice << "\n";
  status << "playing: " << g_uwp_choice << "\n";
  status.flush();

  // The plain game: this folder's own, or the NBA JAM folder's.
  const fs::path nba_jam = ExternalFolder(FolderName(""), "");
  if (pick == 0) return PrepareGame(own, nba_jam, local, true, "", own, status);

  // A mod, in a folder of its own, from the plain game in this folder (or
  // the NBA JAM folder's when this one has none).
  const bool own_has_game = !GameIn(own).empty() || !NbaFindPack(own).empty() ||
                            !NbaFindLiveContainer(own).empty() ||
                            !NbaFindDiscImage(own).empty();
  const fs::path work = own / "games" / names[pick];
  fs::create_directories(work, ec);
  return PrepareGame(work, own_has_game ? own : nba_jam, local, true, g_uwp_choice,
                     own / "mods" / names[pick], status);
}

}  // namespace

std::string NbaUwpChoice() { return g_uwp_choice; }

// Where the game comes from. The app's folder is looked for first:
//
//   D:\DevelopmentFiles\<name>   the console's own folder for loose files
//   <USB drive>:\<name>          the same, on a drive
//
// where <name> is NBA JAM, NBA JAM 2020s or NBA JAM Legends (or near it).
// Everything happens in that folder, which has the room: the game there is
// played as it is (default.xex and data, in the folder or in its game\), or
// unpacked into game\ from an .ojpk, the Xbox Live download or a .iso found
// there. A mod app takes the plain game from the NBA JAM folder when its own
// has none - its unpacked game\ copied, or its download unpacked - and puts
// the mod on it once, from the PS3 .pkg file(s) in its folder (or an opened
// mod in mod\).
//
// With no such folder, LocalState is used the same way, as before.

std::filesystem::path NbaUwpGameRoot() {
  static bool decided = false;
  static fs::path decided_root;
  if (decided) return decided_root;
  decided = true;
  decided_root = []() -> fs::path {
    const fs::path local = NbaUwpLocalState();
    if (local.empty()) return {};
    std::ofstream status(local / "status.txt");
    const std::string variant = NbaUwpVariant();
    std::error_code ec;

    status << "file access: " << NbaRouteFilesThroughFromApp()
           << " file call(s) routed through FromApp\n";
    const fs::path own = ExternalFolder(FolderName(variant), variant);
    const fs::path shared = variant.empty() ? fs::path() : ExternalFolder(FolderName(""), "");
    status << "this app's folder (" << fs::path(FolderName(variant)).string()
           << "): " << (own.empty() ? "not found" : own.string()) << "\n";
    if (!variant.empty()) {
      status << "the plain game's folder (NBA JAM): "
             << (shared.empty() ? "not found" : shared.string()) << "\n";
    }
    if (own.empty()) {
      status << "folders in D:\\DevelopmentFiles:\n" << DevelopmentFilesListing();
    } else if (!fs::is_directory(own, ec)) {
      status << "but the game cannot open it directly (" << ec.message()
             << "); using LocalState instead\n";
    }
    const bool direct = !own.empty() && fs::is_directory(own, ec);
    const fs::path work = direct ? own : local;
    status << "working in " << work.string() << "\n";
    status.flush();

    if (variant == "UWP") return PrepareChosen(own, local, status);
    return PrepareGame(work, shared, local, direct, variant, work, status);
  }();
  return decided_root;
}

void NbaUwpKeepBackButton() {
  try {
    winrt::Windows::UI::Core::SystemNavigationManager::GetForCurrentView().BackRequested(
        [](auto&&, winrt::Windows::UI::Core::BackRequestedEventArgs const& args) {
          args.Handled(true);
        });
  } catch (const winrt::hresult_error&) {
  }
}

namespace {

[[noreturn]] void ShowAndExit(const std::wstring& text) {
  using namespace winrt::Windows::UI;
  // What status.txt says comes first: it names the step that stopped, which
  // is what decides what to do, and the TV is easier to read than Device
  // Portal.
  std::wstring said;
  {
    const std::string st = ReadText(NbaUwpLocalState() / "status.txt");
    said.assign(st.begin(), st.end());
    if (said.size() > 1500) said = L"...\n" + said.substr(said.size() - 1500);
  }
  const std::wstring shown =
      said.empty() ? text : L"What happened:\n\n" + said + L"\n\n" + text;
  bool done = false;
  try {
    Popups::MessageDialog dialog(winrt::hstring(shown), L"NBA JAM: On Fire Edition");
    dialog.ShowAsync().Completed([&done](auto&&, auto&&) { done = true; });
    // Pump the window's events here, on its thread, until the dialog closes.
    auto dispatcher = Core::CoreWindow::GetForCurrentThread().Dispatcher();
    while (!done) {
      dispatcher.ProcessEvents(Core::CoreProcessEventsOption::ProcessOneIfPresent);
      Sleep(16);
    }
  } catch (...) {
  }
  winrt::Windows::ApplicationModel::Core::CoreApplication::Exit();
  std::exit(0);
}

}  // namespace

void NbaUwpNoGame() {
  using namespace winrt::Windows::UI;
  const std::wstring local = NbaUwpLocalState().wstring();
  const std::string variant = NbaUwpVariant();
  const std::wstring wvariant(variant.begin(), variant.end());
  const std::wstring name = FolderName(variant);
  const std::wstring where =
      L"- a folder named \"" + name + L"\" on a USB drive\n"
      L"- D:\\DevelopmentFiles\\" + name + L" (Device Portal, File Explorer, DevelopmentFiles)\n"
      L"- this app's LocalState folder:\n  " + local + L"\n\n";
  if (variant == "UWP") {
    const std::wstring uwp =
        L"No game found.\n\nMake a folder named \"NBA JAM UWP\" in DevelopmentFiles (Device "
        L"Portal, File Explorer) or on a USB drive, and put in it:\n\n"
        L"- the game: your Xbox Live download (the 42-character file with no extension) "
        L"or a .iso. It can instead stay in an \"NBA JAM\" folder beside it.\n"
        L"- a folder named mods, with one folder inside it for each mod, holding that "
        L"mod's PS3 .pkg file(s).\n\n"
        L"Then start the app again and pick the game or a mod.";
    ShowAndExit(uwp);
  }
  const std::wstring text =
      variant.empty()
          ? L"No game found.\n\nPut NBA JAM: On Fire Edition in one of these:\n\n" + where +
                L"as any of: your Xbox Live download (the file with a 42-character name "
                L"and no extension, about 850 MB), a .iso, an .ojpk pack, or the "
                L"unpacked game (default.xex and data).\n\n"
                L"Then start the app again. The first start unpacks it, which takes a "
                L"minute or two; status.txt in LocalState says how it went."
          : L"No game found.\n\nThis app plays the " + wvariant +
                L" mod. Put in one of these:\n\n" + where +
                L"the mod's PS3 .pkg file(s), and the game itself: your Xbox Live "
                L"download (the 42-character file with no extension) or a .iso. The "
                L"game can instead go in an \"NBA JAM\" folder on the USB drive, shared "
                L"with the other two apps. An .ojpk pack of the mod does it all in one "
                L"file.\n\n"
                L"Then start the app again. The first start unpacks the game and "
                L"applies the mod, which takes a few minutes; status.txt in LocalState "
                L"says how it went.";
  ShowAndExit(text);
}

bool NbaModList(std::vector<NbaMod>* mods, size_t* active) {
  mods->clear();
  *active = 0;
  if (g_uwp_names.empty()) return false;
  for (size_t i = 0; i < g_uwp_names.size(); ++i) {
    NbaMod m;
    m.id = g_uwp_names[i];
    m.name = g_uwp_names[i];
    m.path = i == 0 ? g_uwp_own.string() : (g_uwp_own / "mods" / g_uwp_names[i]).string();
    if (m.id == g_uwp_choice) *active = i;
    mods->push_back(std::move(m));
  }
  return true;
}

// An app cannot start another process, but it can ask to be started again:
// the choice is written where the next start reads it, and the app restarts
// into it.
void NbaModSwapTo(const NbaMod& mod) {
  if (mod.id == g_uwp_choice) return;
  const fs::path local = NbaUwpLocalState();
  if (local.empty()) return;
  {
    std::ofstream out(local / "uwp_choice.txt", std::ios::trunc);
    out << mod.id << "\n";
  }
  REXLOG_INFO("mod swap: restarting into '{}'", mod.name);
  try {
    static winrt::Windows::Foundation::IAsyncOperation<
        winrt::Windows::ApplicationModel::Core::AppRestartFailureReason> op{nullptr};
    op = winrt::Windows::ApplicationModel::Core::CoreApplication::RequestRestartAsync(L"");
    op.Completed([](auto const& done, auto&&) {
      try {
        REXLOG_WARN("mod swap: restart refused ({}); close and start the app again",
                    int(done.GetResults()));
      } catch (...) {
      }
    });
  } catch (...) {
    REXLOG_WARN("mod swap: restart not available; close and start the app again");
  }
}

void NbaModRestart() {
  REXLOG_INFO("restart: not available to an app; close it from the console");
}

void NbaModSwapUseRoot(const std::filesystem::path&) {}

void NbaModSwapWaitForPredecessor() {}

bool NbaModSwapIsRelaunch() { return false; }

void NbaModSwapTakeForeground(void*) {}

void NbaStartWatchdog() {}

void NbaWatchdogWatchWindow(void*) {}

void NbaWatchdogCreate(rex::ui::ImGuiDrawer*) {}

// Windows wakes a sleeping thread on its timer tick, which is 15.6 ms
// unless something asks for finer. The game sleeps for a millisecond here
// and there to pace itself and its threads; at the default tick each of
// those can cost a quarter of a 60 Hz frame. timeBeginPeriod is not offered
// to an app, so ntdll is asked directly; without it nothing changes.
void NbaUwpFastTimer() {
  using SetResolutionFn = LONG(NTAPI*)(ULONG, BOOLEAN, PULONG);
  HMODULE ntdll = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, L"ntdll.dll", &ntdll) ||
      !ntdll) {
    return;
  }
  auto set = reinterpret_cast<SetResolutionFn>(GetProcAddress(ntdll, "NtSetTimerResolution"));
  if (!set) {
    REXLOG_WARN("timer: NtSetTimerResolution is not available");
    return;
  }
  ULONG actual = 0;
  const LONG status = set(10000, TRUE, &actual);   // 1 ms, in 100 ns units
  REXLOG_WARN("timer: resolution {:.2f} ms (status {:08X})", actual / 10000.0, uint32_t(status));
}
