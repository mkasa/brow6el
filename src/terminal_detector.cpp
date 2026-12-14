#include "terminal_detector.h"
#include "profile_config.h"
#include <cctype>
#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <iostream>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

// Remote tmux (see inRemoteTmux): -1 not probed yet
static int g_remote_tmux = -1;
// The terminal outside the remote tmux, as it answered XTVERSION, and its
// cell size in pixels (0 if it didn't say)
static std::string g_remote_outer_version;
static int g_remote_cell_width = 0;
static int g_remote_cell_height = 0;

TerminalInfo TerminalDetector::detect() {
  TerminalInfo info = {0};

  info.supports_sixel = checkSixelSupport();
  info.supports_kitty = checkKittySupport();
  info.cell_size_known = true;
  info.supports_sgr_pixels = checkSgrPixelsSupport();

  int cols, rows;
  getTerminalSize(cols, rows);

  if (info.supports_sixel || info.supports_kitty) {
    querySixelGeometry(info.width, info.height);

    // Inside tmux, CSI 14t is answered by tmux, which makes up 16x32-pixel
    // cells unless it learned the outer terminal's real cell size
    if (inTmux()) {
      int cw = atoi(tmuxFormat("#{client_cell_width}").c_str());
      int ch = atoi(tmuxFormat("#{client_cell_height}").c_str());
      if (cw <= 0 || ch <= 0) {
        // Fall back to browser.conf tmux_cell_width/tmux_cell_height
        ProfileConfig &config = ProfileConfig::getInstance();
        cw = config.getTmuxCellWidth();
        ch = config.getTmuxCellHeight();
      }
      if (cw <= 0 || ch <= 0) {
        // Last, ask the outer terminal itself
        queryTmuxOuterCellSize(cw, ch);
      }
      if (cw > 0 && ch > 0) {
        info.width = cols * cw;
        info.height = rows * ch;
      } else {
        info.cell_size_known = false;
      }
    } else if (inRemoteTmux() && g_remote_cell_width > 0 &&
             g_remote_cell_height > 0) {
      // Same problem, but tmux is out of reach; the terminal outside it
      // told us its cell size through passthrough
      info.width = cols * g_remote_cell_width;
      info.height = rows * g_remote_cell_height;
    }

    if (cols > 0 && rows > 0 && info.width > 0 && info.height > 0) {
      info.cell_width = info.width / cols;
      info.cell_height = info.height / rows;

      // Make the page a whole number of cells. Terminals report a pixel size
      // that need not be a multiple of the cell size, and a frame with a
      // fractional last cell gets stretched to fill it, while partial updates
      // are drawn unscaled on the cell grid and so land slightly off.
      // Leave out one row to prevent scrolling after sixel output
      // (the blank line issue in Windows Terminal and others)
      if (info.cell_width > 0 && info.cell_height > 0) {
        info.width = cols * info.cell_width;
        info.height = (rows > 1 ? rows - 1 : rows) * info.cell_height;
      }
    }
  }

  // Ensure we have sensible defaults to avoid division by zero in renderers
  // especially when --force-sixel is used in a non-supporting terminal
  if (info.cell_width <= 0) info.cell_width = 10;
  if (info.cell_height <= 0) info.cell_height = 20;
  if (info.width <= 0) info.width = cols * info.cell_width;
  if (info.height <= 0) info.height = rows * info.cell_height;

  return info;
}

bool TerminalDetector::checkSixelSupport() {
  // Check if stdin is actually a terminal
  if (!isatty(STDIN_FILENO)) {
    return false;
  }

  // Check TERM environment variable for known sixel-capable terminals
  const char *term = getenv("TERM");
  if (term) {
    std::string term_str(term);
    // yaft supports sixel but doesn't report it via DA1
    if (term_str.find("yaft") == 0) {
      return true;
    }
  }

  // Try to query Sixel support via device attributes
  struct termios old_tio, new_tio;
  if (tcgetattr(STDIN_FILENO, &old_tio) != 0) {
    return false;
  }

  new_tio = old_tio;
  new_tio.c_lflag &= ~(ICANON | ECHO);
  tcsetattr(STDIN_FILENO, TCSANOW, &new_tio);

  // Query device attributes (DA1)
  printf("\033[c");
  fflush(stdout);

  char response[128] = {0};
  fd_set fds;
  struct timeval tv;
  FD_ZERO(&fds);
  FD_SET(STDIN_FILENO, &fds);
  tv.tv_sec = 0;
  tv.tv_usec = 200000; // 200ms timeout

  bool supported = false;
  ssize_t got = 0;
  while (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0) {
    ssize_t n = read(STDIN_FILENO, &response[got], sizeof(response) - got - 1);
    if (n < 0) { break; }
    got += n;
    if (got > 0) {
      // Check for Sixel support in device attributes
      // DA1 response with ";4;" or ";4c" indicates Sixel support
      supported =
          (strstr(response, ";4;") != NULL || strstr(response, ";4c") != NULL);
    }
  }

  tcsetattr(STDIN_FILENO, TCSANOW, &old_tio);

  // Clear any remaining input
  tcflush(STDIN_FILENO, TCIFLUSH);

  return supported;
}

bool TerminalDetector::inTmux() {
  const char *tmux = getenv("TMUX");
  return tmux && *tmux;
}

// Send a query and collect the reply until done() is satisfied or the
// terminal goes quiet for wait_usec
static std::string queryTerminal(const char *query,
                                 bool (*done)(const std::string &),
                                 long wait_usec) {
  struct termios old_tio, new_tio;
  if (tcgetattr(STDIN_FILENO, &old_tio) != 0) {
    return "";
  }
  new_tio = old_tio;
  new_tio.c_lflag &= ~(ICANON | ECHO);
  tcsetattr(STDIN_FILENO, TCSANOW, &new_tio);
  tcflush(STDIN_FILENO, TCIFLUSH);

  fputs(query, stdout);
  fflush(stdout);

  std::string response;
  char buf[256];
  for (int attempt = 0; attempt < 8 && !done(response); attempt++) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    struct timeval tv = {0, static_cast<suseconds_t>(wait_usec)};
    if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) {
      break;
    }
    ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    response.append(buf, n);
  }

  tcsetattr(STDIN_FILENO, TCSANOW, &old_tio);
  tcflush(STDIN_FILENO, TCIFLUSH);
  return response;
}

// XTVERSION reply: DCS > | text ST
static std::string parseXtversion(const std::string &response) {
  size_t start = response.find("\033P>|");
  if (start == std::string::npos) {
    return "";
  }
  start += 4;
  size_t end = response.find("\033\\", start);
  if (end == std::string::npos) {
    return "";
  }
  return response.substr(start, end - start);
}

bool TerminalDetector::inRemoteTmux() {
  if (g_remote_tmux >= 0) {
    return g_remote_tmux == 1;
  }
  g_remote_tmux = 0;
  if (inTmux() || !isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
    return false;
  }
  // tmux sets TERM to screen* or tmux*, and ssh passes TERM on; don't
  // bother other terminals with the query
  const char *term = getenv("TERM");
  if (!term || (strncmp(term, "screen", 6) != 0 && strncmp(term, "tmux", 4) != 0)) {
    return false;
  }

  // XTVERSION, then DA1 as a sentinel every terminal answers
  std::string own = parseXtversion(queryTerminal(
      "\033[>0q\033[c",
      [](const std::string &r) {
        size_t da = r.find("\033[?");
        return da != std::string::npos && r.find('c', da) != std::string::npos;
      },
      200000));
  if (own.compare(0, 4, "tmux") != 0) {
    return false;
  }
  g_remote_tmux = 1;

  // Ask the terminal outside it through passthrough. tmux drops the replies
  // to Kitty graphics and DA1 queries sent this way, but hands the replies
  // to XTVERSION and CSI 16 t (cell size) to the pane. The terminal answers
  // in order, so the cell-size reply also marks the end.
  std::string response = queryTerminal(
      "\033Ptmux;\033\033[>0q\033\033[16t\033\\",
      [](const std::string &r) {
        size_t start = r.find("\033[6;");
        return start != std::string::npos && r.find('t', start) != std::string::npos;
      },
      300000);
  g_remote_outer_version = parseXtversion(response);
  size_t start = response.find("\033[6;");
  int h = 0, w = 0;
  if (start != std::string::npos &&
      sscanf(response.c_str() + start, "\033[6;%d;%dt", &h, &w) == 2 &&
      w > 0 && h > 0) {
    g_remote_cell_width = w;
    g_remote_cell_height = h;
  }
  return true;
}

std::string TerminalDetector::tmuxFormat(const char *format) {
  // Target this pane explicitly; without -t tmux uses the active pane
  std::string cmd = "tmux display-message -p";
  const char *pane = getenv("TMUX_PANE");
  if (pane && *pane == '%' && strspn(pane + 1, "0123456789") == strlen(pane + 1)) {
    cmd += std::string(" -t '") + pane + "'";
  }
  cmd += std::string(" '") + format + "' 2>/dev/null";
  FILE *p = popen(cmd.c_str(), "r");
  if (!p) {
    return "";
  }
  std::string out;
  char buf[256];
  while (fgets(buf, sizeof(buf), p)) {
    out += buf;
  }
  pclose(p);
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
    out.pop_back();
  }
  return out;
}

bool TerminalDetector::queryTmuxOuterCellSize(int &cell_width,
                                              int &cell_height) {
  // Asked once: later calls come from the resize handler, when the input
  // thread owns stdin, and a font-size change is rare next to a resize
  static bool asked = false;
  static int cached_w = 0, cached_h = 0;
  if (!asked) {
    asked = true;
    // The reply arrives as input to the client's active pane, so only ask
    // when that pane is this one; otherwise it would be typed elsewhere
    if (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) &&
        tmuxFormat("#{pane_active}#{window_active}") == "11" &&
        atoi(tmuxFormat("#{session_attached}").c_str()) > 0 &&
        ensureTmuxPassthrough()) {
      struct termios old_tio, new_tio;
      if (tcgetattr(STDIN_FILENO, &old_tio) == 0) {
        new_tio = old_tio;
        new_tio.c_lflag &= ~(ICANON | ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &new_tio);
        tcflush(STDIN_FILENO, TCIFLUSH);

        // CSI 16 t (report cell size in pixels) inside a tmux passthrough.
        // tmux doesn't recognise the reply, CSI 6 ; height ; width t, and
        // hands it to the active pane as if it were typed.
        printf("\033Ptmux;\033\033[16t\033\\");
        fflush(stdout);

        std::string response;
        char buf[64];
        for (int attempt = 0; attempt < 4; attempt++) {
          fd_set fds;
          FD_ZERO(&fds);
          FD_SET(STDIN_FILENO, &fds);
          struct timeval tv = {0, 150000};
          if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) {
            break;
          }
          ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
          if (n <= 0) {
            break;
          }
          response.append(buf, n);
          size_t start = response.find("\033[6;");
          int h = 0, w = 0;
          if (start != std::string::npos &&
              response.find('t', start) != std::string::npos &&
              sscanf(response.c_str() + start, "\033[6;%d;%dt", &h, &w) == 2) {
            if (w > 0 && h > 0) {
              cached_w = w;
              cached_h = h;
            }
            break;
          }
        }

        tcsetattr(STDIN_FILENO, TCSANOW, &old_tio);
        tcflush(STDIN_FILENO, TCIFLUSH);
      }
    }
  }
  if (cached_w <= 0 || cached_h <= 0) {
    return false;
  }
  cell_width = cached_w;
  cell_height = cached_h;
  return true;
}

bool TerminalDetector::ensureTmuxPassthrough() {
  std::string value = tmuxFormat("#{allow-passthrough}");
  if (value == "on" || value == "all") {
    return true;
  }
  // Turn it on for this pane only; the user's global setting is untouched
  std::string cmd = "tmux set-option -p";
  const char *pane = getenv("TMUX_PANE");
  if (pane && *pane == '%' && strspn(pane + 1, "0123456789") == strlen(pane + 1)) {
    cmd += std::string(" -t '") + pane + "'";
  }
  cmd += " allow-passthrough on >/dev/null 2>&1";
  return system(cmd.c_str()) == 0;
}

std::string TerminalDetector::terminalVersion() {
  if (inTmux()) {
    return tmuxFormat("#{client_termtype}");
  }
  if (inRemoteTmux()) {
    return g_remote_outer_version;
  }
  if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
    return "";
  }

  struct termios old_tio, new_tio;
  if (tcgetattr(STDIN_FILENO, &old_tio) != 0) {
    return "";
  }
  new_tio = old_tio;
  new_tio.c_lflag &= ~(ICANON | ECHO);
  tcsetattr(STDIN_FILENO, TCSANOW, &new_tio);

  // XTVERSION, then DA1 as a sentinel every terminal answers, so terminals
  // that ignore XTVERSION don't cost the whole timeout
  printf("\033[>0q\033[c");
  fflush(stdout);

  std::string response;
  char buf[256];
  for (int attempt = 0; attempt < 5; attempt++) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    struct timeval tv = {0, 200000};
    if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) {
      break;
    }
    ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    response.append(buf, n);
    // DA1 reply ends in 'c' after "\033[?"; once it's in, we're done
    size_t da = response.find("\033[?");
    if (da != std::string::npos && response.find('c', da) != std::string::npos) {
      break;
    }
  }

  tcsetattr(STDIN_FILENO, TCSANOW, &old_tio);
  tcflush(STDIN_FILENO, TCIFLUSH);

  // Reply: DCS > | text ST
  size_t start = response.find("\033P>|");
  if (start == std::string::npos) {
    return "";
  }
  start += 4;
  size_t end = response.find("\033\\", start);
  if (end == std::string::npos) {
    return "";
  }
  return response.substr(start, end - start);
}

bool TerminalDetector::checkKittySupportInTmux() {
  // Replies to passthrough queries never come back through tmux, so go by
  // the outer terminal tmux identified (XTVERSION), e.g. "WezTerm 2024..."
  std::string type = tmuxFormat("#{client_termtype}");
  std::string name = tmuxFormat("#{client_termname}");
  for (char &c : type) c = tolower((unsigned char)c);
  for (char &c : name) c = tolower((unsigned char)c);
  return type.find("wezterm") != std::string::npos ||
         type.find("kitty") != std::string::npos ||
         type.find("ghostty") != std::string::npos ||
         name.find("kitty") != std::string::npos ||
         name.find("ghostty") != std::string::npos;
}

bool TerminalDetector::checkSgrPixelsSupport() {
  if (!isatty(STDIN_FILENO)) {
    return false;
  }

  struct termios old_tio, new_tio;
  if (tcgetattr(STDIN_FILENO, &old_tio) != 0) {
    return false;
  }
  new_tio = old_tio;
  new_tio.c_lflag &= ~(ICANON | ECHO);
  tcsetattr(STDIN_FILENO, TCSANOW, &new_tio);

  // Ask whether SGR-Pixels mouse mode (1016) is known (DECRQM), and for the
  // terminal name (XTVERSION). Konsole reports pixels in mode 1016 but does
  // not answer DECRQM, so it is recognised by name.
  printf("\033[?1016$p\033[>q");
  fflush(stdout);

  char response[256] = {0};
  ssize_t got = 0;
  fd_set fds;
  struct timeval tv;
  FD_ZERO(&fds);
  FD_SET(STDIN_FILENO, &fds);
  tv.tv_sec = 0;
  tv.tv_usec = 200000;
  while (got < (ssize_t)sizeof(response) - 1 &&
         select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0) {
    ssize_t n = read(STDIN_FILENO, response + got, sizeof(response) - got - 1);
    if (n <= 0) {
      break;
    }
    got += n;
    if (strstr(response, "\033\\")) {
      break; // XTVERSION is the last answer
    }
  }

  tcsetattr(STDIN_FILENO, TCSANOW, &old_tio);
  tcflush(STDIN_FILENO, TCIFLUSH);

  // DECRQM answer: CSI ? 1016 ; Ps $ y, where Ps 0 means not recognised
  int mode = 0, state = 0;
  const char *decrqm = strstr(response, "\033[?1016;");
  if (decrqm && sscanf(decrqm, "\033[?%d;%d$y", &mode, &state) == 2 &&
      state != 0) {
    return true;
  }
  return strstr(response, ">|Konsole") != nullptr;
}

bool TerminalDetector::checkKittySupport() {
  // Check if stdin is actually a terminal
  if (!isatty(STDIN_FILENO)) {
    return false;
  }

  if (inTmux()) {
    return checkKittySupportInTmux();
  }

  if (inRemoteTmux()) {
    // A Kitty query would be swallowed by tmux either way, so go by the
    // name of the terminal outside it
    std::string outer = g_remote_outer_version;
    for (char &c : outer) c = tolower((unsigned char)c);
    return outer.find("wezterm") != std::string::npos ||
           outer.find("kitty") != std::string::npos ||
           outer.find("ghostty") != std::string::npos;
  }

  // Check TERM environment variable for known kitty-capable terminals
  const char *term = getenv("TERM");
  if (term) {
    std::string term_str(term);
    // Known terminals that support kitty graphics protocol
    if (term_str.find("kitty") != std::string::npos ||
        term_str.find("xterm-kitty") != std::string::npos) {
      return true;
    }
  }

  // Check TERM_PROGRAM for ghostty and wezterm
  const char *term_program = getenv("TERM_PROGRAM");
  if (term_program) {
    std::string program(term_program);
    if (program.find("ghostty") != std::string::npos ||
        program.find("WezTerm") != std::string::npos) {
      return true;
    }
  }

  // Try to query kitty graphics protocol support
  struct termios old_tio, new_tio;
  if (tcgetattr(STDIN_FILENO, &old_tio) != 0) {
    return false;
  }

  new_tio = old_tio;
  new_tio.c_lflag &= ~(ICANON | ECHO);
  tcsetattr(STDIN_FILENO, TCSANOW, &new_tio);

  // Send a query action with a small 1x1 image to test support
  printf("\033_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\033\\");
  fflush(stdout);

  char response[512] = {0};
  fd_set fds;
  struct timeval tv;
  FD_ZERO(&fds);
  FD_SET(STDIN_FILENO, &fds);
  tv.tv_sec = 0;
  tv.tv_usec = 300000; // 300ms timeout

  bool has_graphics_response = false;
  ssize_t got = 0;

  // Read response with multiple attempts
  for (int attempt = 0; attempt < 3 && !has_graphics_response; attempt++) {
    if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0) {
      ssize_t n = read(STDIN_FILENO, response + got, sizeof(response) - got - 1);
      if (n > 0) {
        got += n;
        // Check for kitty graphics protocol response (OK or error)
        if (strstr(response, "\033_Gi=31") != NULL || 
            strstr(response, "_Gi=31") != NULL) {
          has_graphics_response = true;
        }
      }
    }
    // Reset for next read
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    tv.tv_sec = 0;
    tv.tv_usec = 100000;
  }

  tcsetattr(STDIN_FILENO, TCSANOW, &old_tio);
  tcflush(STDIN_FILENO, TCIFLUSH);

  return has_graphics_response;
}

bool TerminalDetector::checkKittyShmSupport() {
  if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
    return false;
  }

  // Through tmux the probe's reply never comes back, and the outer terminal
  // may well be on another machine anyway
  if (inTmux() || inRemoteTmux()) {
    return false;
  }

  // Escape hatch: BROW6EL_KITTY_SHM=0 forces direct (base64) transmission
  const char *env = getenv("BROW6EL_KITTY_SHM");
  if (env && strcmp(env, "0") == 0) {
    return false;
  }

  // Create a 1x1 RGB image in shared memory for the terminal to read
  char name[32];
  snprintf(name, sizeof(name), "/b6el-probe-%d", (int)getpid());
  shm_unlink(name);
  int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
  if (fd < 0) {
    return false;
  }
  const unsigned char pixel[3] = {0, 0, 0};
  bool ok = ftruncate(fd, sizeof(pixel)) == 0;
  if (ok) {
    void *map = mmap(nullptr, sizeof(pixel), PROT_WRITE, MAP_SHARED, fd, 0);
    ok = map != MAP_FAILED;
    if (ok) {
      memcpy(map, pixel, sizeof(pixel));
      munmap(map, sizeof(pixel));
    }
  }
  close(fd);
  if (!ok) {
    shm_unlink(name);
    return false;
  }

  // Payload is the base64-encoded shm name
  static const char b64[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string encoded;
  size_t len = strlen(name);
  for (size_t i = 0; i < len; i += 3) {
    uint32_t n = (unsigned char)name[i] << 16;
    if (i + 1 < len) n |= (unsigned char)name[i + 1] << 8;
    if (i + 2 < len) n |= (unsigned char)name[i + 2];
    encoded.push_back(b64[(n >> 18) & 63]);
    encoded.push_back(b64[(n >> 12) & 63]);
    encoded.push_back(i + 1 < len ? b64[(n >> 6) & 63] : '=');
    encoded.push_back(i + 2 < len ? b64[n & 63] : '=');
  }

  struct termios old_tio, new_tio;
  if (tcgetattr(STDIN_FILENO, &old_tio) != 0) {
    shm_unlink(name);
    return false;
  }
  new_tio = old_tio;
  new_tio.c_lflag &= ~(ICANON | ECHO);
  tcsetattr(STDIN_FILENO, TCSANOW, &new_tio);

  // a=q: load and validate without storing; the terminal replies OK or error
  printf("\033_Gi=32,s=1,v=1,a=q,t=s,f=24,S=3;%s\033\\", encoded.c_str());
  fflush(stdout);

  char response[512] = {0};
  ssize_t got = 0;
  bool answered = false;
  bool supported = false;
  for (int attempt = 0; attempt < 3 && !answered; attempt++) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = attempt == 0 ? 300000 : 100000;
    if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) {
      continue;
    }
    ssize_t n = read(STDIN_FILENO, response + got, sizeof(response) - got - 1);
    if (n <= 0) {
      continue;
    }
    got += n;
    const char *reply = strstr(response, "_Gi=32;");
    if (reply && strstr(reply, "\033\\")) {
      answered = true;
      supported = strncmp(reply + 7, "OK", 2) == 0;
    }
  }

  tcsetattr(STDIN_FILENO, TCSANOW, &old_tio);
  tcflush(STDIN_FILENO, TCIFLUSH);

  // The terminal is supposed to unlink after reading; make sure it's gone
  shm_unlink(name);

  return supported;
}

void TerminalDetector::querySixelGeometry(int &width, int &height) {
  struct termios old_tio, new_tio;
  tcgetattr(STDIN_FILENO, &old_tio);
  new_tio = old_tio;
  new_tio.c_lflag &= ~(ICANON | ECHO);
  tcsetattr(STDIN_FILENO, TCSANOW, &new_tio);

  // Method 1: Try Sixel geometry query (works on mlterm, xterm)
  printf("\033[?2;1;0S");
  fflush(stdout);

  char response[128] = {0};
  fd_set fds;
  struct timeval tv;
  FD_ZERO(&fds);
  FD_SET(STDIN_FILENO, &fds);
  tv.tv_sec = 0;
  tv.tv_usec = 100000;

  bool got_response = false;
  ssize_t got = 0;
  while (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0) {
    ssize_t n = read(STDIN_FILENO, &response[got], sizeof(response) - got - 1);
    if (n < 0) { break; }
    got += n;
    if (got > 0 && sscanf(response, "\033[?2;0;%d;%dS", &width, &height) == 2) {
      if (width > 0 && height > 0) {
        got_response = true;
      }
    }
  }

  // Method 2: Try XTerm window size query (works on Windows Terminal, many
  // others)
  if (!got_response) {
    tcflush(STDIN_FILENO, TCIFLUSH);
    memset(response, 0, sizeof(response));

    printf("\033[14t");
    fflush(stdout);

    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    tv.tv_sec = 0;
    tv.tv_usec = 100000;

    ssize_t got = 0;
    while (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0) {
      ssize_t n = read(STDIN_FILENO, &response[got], sizeof(response) - got - 1);
      if (n < 0) { break; }
      got += n;
      if (got > 0) {
        int h = 0, w = 0;
        if (sscanf(response, "\033[4;%d;%dt", &h, &w) == 2) {
          if (w > 0 && h > 0) {
            width = w;
            height = h;
            got_response = true;
          }
        }
      }
    }
  }

  // Method 3: Try ioctl pixel dimensions (if available)
  if (!got_response) {
    struct winsize w;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0) {
      if (w.ws_xpixel > 0 && w.ws_ypixel > 0) {
        width = w.ws_xpixel;
        height = w.ws_ypixel;
        got_response = true;
      }
    }
  }

  tcsetattr(STDIN_FILENO, TCSANOW, &old_tio);
  tcflush(STDIN_FILENO, TCIFLUSH);

  // The answers above are not always the window size: Konsole answers the
  // sixel geometry query with its maximum image size (16384x16144), which
  // made every frame that size and Konsole drew nothing. An image cannot be
  // larger than the window, so clamp to the window's pixel size when the
  // terminal reports it.
  if (got_response) {
    struct winsize w;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_xpixel > 0 &&
        w.ws_ypixel > 0) {
      width = std::min(width, (int)w.ws_xpixel);
      height = std::min(height, (int)w.ws_ypixel);
    }
  }

  // Fallback: Use better defaults for modern terminals
  if (!got_response || width <= 0 || height <= 0) {
    int cols, rows;
    getTerminalSize(cols, rows);
    // Modern terminals typically use 10x20 pixel cells (not 8x16)
    width = cols * 10;
    height = rows * 20;
  }
}

void TerminalDetector::getTerminalSize(int &cols, int &rows) {
  struct winsize w;
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0) {
    cols = w.ws_col;
    rows = w.ws_row;
  } else {
    cols = 80;
    rows = 24;
  }
}