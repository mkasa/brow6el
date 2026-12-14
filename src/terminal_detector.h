#pragma once

#include <string>

struct TerminalInfo {
  int width;
  int height;
  int cell_width;
  int cell_height;
  bool supports_sixel;
  bool supports_kitty;
  // False when the pixel geometry is a guess (e.g. tmux doesn't know the
  // outer terminal's cell size and no override is configured)
  bool cell_size_known;
  bool supports_sgr_pixels; // Mouse reports in pixels (DEC mode 1016)
};

class TerminalDetector {
public:
  static TerminalInfo detect();
  // Ask the terminal whether it can read Kitty images from POSIX shared
  // memory (t=s). Only valid before the input handler starts reading stdin.
  static bool checkKittyShmSupport();

  // tmux support: graphics must go through DCS passthrough, and graphics
  // queries sent that way are never answered, so ask tmux itself instead.
  static bool inTmux();
  // True when the terminal answers XTVERSION as tmux but $TMUX is unset:
  // tmux runs on another machine (e.g. a gateway this shell was reached from
  // by ssh or qlogin), so graphics still need its passthrough, but this
  // process can't ask it anything with the tmux command. Probes once and
  // caches; first call only before the input handler starts reading stdin.
  static bool inRemoteTmux();
  // Expand a tmux format for this pane, e.g. "#{pane_top}"; "" on failure
  static std::string tmuxFormat(const char *format);
  // Make sure tmux forwards passthrough from this pane; false if it can't
  static bool ensureTmuxPassthrough();
  // Ask the terminal outside tmux for its cell size in pixels (CSI 16 t
  // through passthrough); false if it doesn't answer. Asks only once, and
  // only while this pane is the active one, since that is where tmux
  // delivers the reply.
  static bool queryTmuxOuterCellSize(int &cell_width, int &cell_height);

  // The terminal's name and version, e.g. "WezTerm 20240203-110809-5046fc22"
  // (XTVERSION; inside tmux, what tmux learned about the outer terminal).
  // "" if unknown. Only valid before the input handler starts reading stdin.
  static std::string terminalVersion();

private:
  static bool checkSixelSupport();
  static bool checkKittySupport();
  static bool checkKittySupportInTmux();
  static bool checkSgrPixelsSupport();
  static void querySixelGeometry(int &width, int &height);
  static void getTerminalSize(int &cols, int &rows);
};
