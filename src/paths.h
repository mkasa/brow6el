#pragma once

#include <string>
#include <sys/stat.h>

#include "platform_paths.h"

// Directory holding bundled data, or empty if unknown: the executable's
// directory on Linux, the app bundle's Contents/Resources on macOS.
inline std::string GetDataDir() {
  if (platform::executablePath().empty()) {
    return "";
  }
  return platform::resourceDir();
}

// Path of a bundled data file or directory. The build directory and the
// portable package keep data next to the executable, while the AppImage has
// the executable in usr/bin and some data one level up in usr/, so look in
// both places and prefer the executable's directory.
inline std::string GetDataPath(const std::string &name) {
  std::string data_dir = GetDataDir();
  if (data_dir.empty()) {
    return name;
  }
  struct stat st;
  std::string path = data_dir + "/" + name;
  if (stat(path.c_str(), &st) == 0) {
    return path;
  }
  size_t last_slash = data_dir.find_last_of('/');
  if (last_slash != std::string::npos) {
    std::string parent_path = data_dir.substr(0, last_slash) + "/" + name;
    if (stat(parent_path.c_str(), &st) == 0) {
      return parent_path;
    }
  }
  return path;
}
