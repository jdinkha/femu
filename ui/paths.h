#pragma once
#include <filesystem>
#include <string>

// Where femu keeps its own files (femu_config.txt, imgui.ini).
//
// femu is "portable first": if the folder containing the exe is writable -
// e.g. it was unzipped onto the Desktop or into Downloads - settings live right
// next to it, so the whole install can be moved or deleted as one folder.
// If it isn't writable (e.g. installed under Program Files), settings go to the
// per-user app-data folder instead (%APPDATA%\femu\femu on Windows,
// ~/.local/share/femu/femu on Linux, ~/Library/Application Support/femu/femu
// on macOS).
//
// Called once at startup; never fails - as a last resort it returns the
// current working directory, which is what femu used before.
std::filesystem::path FindDataDir();

// SDL hands out UTF-8 strings, but on Windows std::filesystem::path(std::string)
// assumes the local ANSI code page, which mangles non-ASCII paths (e.g. a
// username like "José" inside %APPDATA%). Use these two helpers at every
// boundary between SDL/ImGui strings and std::filesystem.
std::filesystem::path PathFromUtf8(const std::string& utf8);
std::string Utf8FromPath(const std::filesystem::path& path);
