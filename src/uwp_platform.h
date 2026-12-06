// NBA JAM: On Fire Edition - what the Xbox build does instead
//
// See uwp_platform.cpp.

#pragma once

#include <filesystem>
#include <string>

// The app's own writable folder, LocalState. The package itself is installed
// read-only, so saves cannot go beside the game the way they do on a PC.
// Empty if the app has no package identity, which only happens when the
// executable is started outside its package.
std::filesystem::path NbaUwpLocalState();

// The game root on the console. The package holds only the program; the game
// lives in LocalState\game, unpacked there on first launch from the Xbox Live
// container the player copied into LocalState through Device Portal. Empty if
// there is neither. What happened is written to LocalState\status.txt, since
// this runs before there is a log.
std::filesystem::path NbaUwpGameRoot();

// Which app this is: "" for the base game, else the mod it plays ("2020s",
// "Legends"), from the package name OpenJam.NBAJamOFE[.<mod>]. A mod app
// takes only a pack from tools/xbox_pack.py, never the Xbox Live container.
std::string NbaUwpVariant();

// With no game found, say what to do on screen and end the app, rather than
// leaving the player at a splash screen that closes. Does not return.
[[noreturn]] void NbaUwpNoGame();

// In NBA JAM UWP, the game picked at start ("Base game" or a mod's folder
// name), which gets saves of its own; empty in the other apps.
std::string NbaUwpChoice();

// Keeps B for the game. On the console B is also the system's Back, and an
// app that leaves Back unhandled is closed back to the home screen.
void NbaUwpKeepBackButton();

// Asks Windows for 1 ms timer precision, so the game's short sleeps wake on
// time rather than on the default 15.6 ms tick. Once, at startup.
void NbaUwpFastTimer();
