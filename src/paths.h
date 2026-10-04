#pragma once

#include <string>
#include <sys/stat.h>
#include <unistd.h>

// Directory containing the running executable, or empty if unknown
inline std::string GetExecutableDir() {
  char exe_path[1024];
  ssize_t len = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
  if (len == -1) {
    return "";
  }
  exe_path[len] = '\0';
  std::string exe_dir = exe_path;
  size_t last_slash = exe_dir.find_last_of('/');
  if (last_slash == std::string::npos) {
    return "";
  }
  return exe_dir.substr(0, last_slash);
}

// Path of a bundled data file or directory. The build directory and the
// portable package keep data next to the executable, while the AppImage has
// the executable in usr/bin and some data one level up in usr/, so look in
// both places and prefer the executable's directory.
inline std::string GetDataPath(const std::string &name) {
  std::string exe_dir = GetExecutableDir();
  if (exe_dir.empty()) {
    return name;
  }
  struct stat st;
  std::string path = exe_dir + "/" + name;
  if (stat(path.c_str(), &st) == 0) {
    return path;
  }
  size_t last_slash = exe_dir.find_last_of('/');
  if (last_slash != std::string::npos) {
    std::string parent_path = exe_dir.substr(0, last_slash) + "/" + name;
    if (stat(parent_path.c_str(), &st) == 0) {
      return parent_path;
    }
  }
  return path;
}
