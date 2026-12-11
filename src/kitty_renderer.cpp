#include "kitty_renderer.h"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <mutex>
#include <random>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <termios.h>
#include <unistd.h>
#include <zlib.h>

// Global terminal mutex (shared with sixel)
extern std::mutex g_terminal_mutex;

// Global instance for dialog cropping
static KittyRenderer* g_kitty_renderer_instance = nullptr;

// Whether the terminal accepted a shared-memory probe at startup
static bool g_kitty_shm_enabled = false;

void KittyRenderer::setSharedMemoryEnabled(bool enabled) {
  g_kitty_shm_enabled = enabled;
}

// zlib-compress base64 frames (o=z). Pays off wherever the bytes travel over
// a link, such as SSH; shared-memory frames are never compressed
static bool g_kitty_zlib_enabled = true;

void KittyRenderer::setZlibEnabled(bool enabled) {
  g_kitty_zlib_enabled = enabled;
}

static bool g_kitty_partial_enabled = true;

void KittyRenderer::setPartialUpdatesEnabled(bool enabled) {
  g_kitty_partial_enabled = enabled;
}

// Unicode placeholders (U=1): images are uploaded as virtual placements and
// shown by printing U+10EEEE placeholder characters in the cells they cover,
// with the image ID as the foreground colour. The terminal (and tmux) then
// treat the picture like text: it scrolls, clips to its pane and disappears
// with the text around it instead of lingering as a free-floating overlay.
static bool g_placeholders = false;

void KittyRenderer::setUnicodePlaceholders(bool enabled) {
  g_placeholders = enabled;
}

bool KittyRenderer::unicodePlaceholders() { return g_placeholders; }

// Row/column diacritics from the Kitty spec (gen/rowcolumn-diacritics.txt):
// the Nth entry marks row or column N of a placeholder cell
static const uint32_t kDiacritics[] = {
    0x0305, 0x030D, 0x030E, 0x0310, 0x0312, 0x033D, 0x033E, 0x033F,
    0x0346, 0x034A, 0x034B, 0x034C, 0x0350, 0x0351, 0x0352, 0x0357,
    0x035B, 0x0363, 0x0364, 0x0365, 0x0366, 0x0367, 0x0368, 0x0369,
    0x036A, 0x036B, 0x036C, 0x036D, 0x036E, 0x036F, 0x0483, 0x0484,
    0x0485, 0x0486, 0x0487, 0x0592, 0x0593, 0x0594, 0x0595, 0x0597,
    0x0598, 0x0599, 0x059C, 0x059D, 0x059E, 0x059F, 0x05A0, 0x05A1,
    0x05A8, 0x05A9, 0x05AB, 0x05AC, 0x05AF, 0x05C4, 0x0610, 0x0611,
    0x0612, 0x0613, 0x0614, 0x0615, 0x0616, 0x0617, 0x0657, 0x0658,
    0x0659, 0x065A, 0x065B, 0x065D, 0x065E, 0x06D6, 0x06D7, 0x06D8,
    0x06D9, 0x06DA, 0x06DB, 0x06DC, 0x06DF, 0x06E0, 0x06E1, 0x06E2,
    0x06E4, 0x06E7, 0x06E8, 0x06EB, 0x06EC, 0x0730, 0x0732, 0x0733,
    0x0735, 0x0736, 0x073A, 0x073D, 0x073F, 0x0740, 0x0741, 0x0743,
    0x0745, 0x0747, 0x0749, 0x074A, 0x07EB, 0x07EC, 0x07ED, 0x07EE,
    0x07EF, 0x07F0, 0x07F1, 0x07F3, 0x0816, 0x0817, 0x0818, 0x0819,
    0x081B, 0x081C, 0x081D, 0x081E, 0x081F, 0x0820, 0x0821, 0x0822,
    0x0823, 0x0825, 0x0826, 0x0827, 0x0829, 0x082A, 0x082B, 0x082C,
    0x082D, 0x0951, 0x0953, 0x0954, 0x0F82, 0x0F83, 0x0F86, 0x0F87,
    0x135D, 0x135E, 0x135F, 0x17DD, 0x193A, 0x1A17, 0x1A75, 0x1A76,
    0x1A77, 0x1A78, 0x1A79, 0x1A7A, 0x1A7B, 0x1A7C, 0x1B6B, 0x1B6D,
    0x1B6E, 0x1B6F, 0x1B70, 0x1B71, 0x1B72, 0x1B73, 0x1CD0, 0x1CD1,
    0x1CD2, 0x1CDA, 0x1CDB, 0x1CE0, 0x1DC0, 0x1DC1, 0x1DC3, 0x1DC4,
    0x1DC5, 0x1DC6, 0x1DC7, 0x1DC8, 0x1DC9, 0x1DCB, 0x1DCC, 0x1DD1,
    0x1DD2, 0x1DD3, 0x1DD4, 0x1DD5, 0x1DD6, 0x1DD7, 0x1DD8, 0x1DD9,
    0x1DDA, 0x1DDB, 0x1DDC, 0x1DDD, 0x1DDE, 0x1DDF, 0x1DE0, 0x1DE1,
    0x1DE2, 0x1DE3, 0x1DE4, 0x1DE5, 0x1DE6, 0x1DFE, 0x20D0, 0x20D1,
    0x20D4, 0x20D5, 0x20D6, 0x20D7, 0x20DB, 0x20DC, 0x20E1, 0x20E7,
    0x20E9, 0x20F0, 0x2CEF, 0x2CF0, 0x2CF1, 0x2DE0, 0x2DE1, 0x2DE2,
    0x2DE3, 0x2DE4, 0x2DE5, 0x2DE6, 0x2DE7, 0x2DE8, 0x2DE9, 0x2DEA,
    0x2DEB, 0x2DEC, 0x2DED, 0x2DEE, 0x2DEF, 0x2DF0, 0x2DF1, 0x2DF2,
    0x2DF3, 0x2DF4, 0x2DF5, 0x2DF6, 0x2DF7, 0x2DF8, 0x2DF9, 0x2DFA,
    0x2DFB, 0x2DFC, 0x2DFD, 0x2DFE, 0x2DFF, 0xA66F, 0xA67C, 0xA67D,
    0xA6F0, 0xA6F1, 0xA8E0, 0xA8E1, 0xA8E2, 0xA8E3, 0xA8E4, 0xA8E5,
    0xA8E6, 0xA8E7, 0xA8E8, 0xA8E9, 0xA8EA, 0xA8EB, 0xA8EC, 0xA8ED,
    0xA8EE, 0xA8EF, 0xA8F0, 0xA8F1, 0xAAB0, 0xAAB2, 0xAAB3, 0xAAB7,
    0xAAB8, 0xAABE, 0xAABF, 0xAAC1, 0xFE20, 0xFE21, 0xFE22, 0xFE23,
    0xFE24, 0xFE25, 0xFE26, 0x10A0F, 0x10A38, 0x1D185, 0x1D186, 0x1D187,
    0x1D188, 0x1D189, 0x1D1AA, 0x1D1AB, 0x1D1AC, 0x1D1AD, 0x1D242, 0x1D243,
    0x1D244,
};
static const int kNumDiacritics = sizeof(kDiacritics) / sizeof(kDiacritics[0]);

static void appendUtf8(std::string &out, uint32_t cp) {
  if (cp < 0x80) {
    out += (char)cp;
  } else if (cp < 0x800) {
    out += (char)(0xC0 | (cp >> 6));
    out += (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += (char)(0xE0 | (cp >> 12));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  } else {
    out += (char)(0xF0 | (cp >> 18));
    out += (char)(0x80 | ((cp >> 12) & 0x3F));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  }
}

// Fill the cols x rows cells at 0-based (col0, row0) with placeholders for
// image_id. Every cell carries its own row and column diacritics: a cell
// without them inherits from its left neighbour, which stops being true once
// a later patch overwrites the cells in between. Columns past the diacritics
// table have to inherit. IDs fit in 24 bits, so the colour alone identifies
// the image.
static void flushPassthrough();

static void writePlaceholders(uint32_t image_id, int col0, int row0, int cols,
                              int rows) {
  // The image has to reach the terminal before the cells that show it
  flushPassthrough();
  std::string out;
  out.reserve((size_t)rows * (cols * 12 + 48));
  char sgr[64];
  snprintf(sgr, sizeof(sgr), "\033[38;2;%u;%u;%um", (image_id >> 16) & 0xFF,
           (image_id >> 8) & 0xFF, image_id & 0xFF);
  for (int r = 0; r < rows && r < kNumDiacritics; r++) {
    out += "\033[" + std::to_string(row0 + r + 1) + ";" +
           std::to_string(col0 + 1) + "H";
    out += sgr;
    for (int c = 0; c < cols; c++) {
      appendUtf8(out, 0x10EEEE);
      if (c < kNumDiacritics) {
        appendUtf8(out, kDiacritics[r]);
        appendUtf8(out, kDiacritics[c]);
      }
    }
    out += "\033[39m";
  }
  fwrite(out.data(), 1, out.size(), stdout);
}

static bool g_tmux_passthrough = false;
static int g_pane_top = 0;
static int g_pane_left = 0;
// Outer-terminal CUP sent inside every passthrough (see moveCursor)
static std::string g_tmux_cursor = "\033[1;1H";

void KittyRenderer::setTmuxPassthrough(bool enabled) {
  g_tmux_passthrough = enabled;
}

void KittyRenderer::setPaneOffset(int pane_top, int pane_left) {
  g_pane_top = pane_top;
  g_pane_left = pane_left;
  g_tmux_cursor = "\033[" + std::to_string(pane_top + 1) + ";" +
                  std::to_string(pane_left + 1) + "H";
}

// tmux passthrough: "\033Ptmux;" + payload with every ESC doubled + "\033\\".
// Each payload command carries the cursor position it is placed at.
//
// After forwarding a passthrough tmux resets the outer terminal's modes
// (tty_invalidate): mouse reporting goes off and the cursor is shown at the
// top left until tmux next redraws the pane. A frame sent as hundreds of
// separate passthroughs keeps flipping the mouse pointer's shape and flashes
// the cursor, so a render batches its commands into as few as it can.
static std::string g_passthrough_batch;
static bool g_passthrough_batching = false;
// tmux drops an escape sequence longer than input-buffer-size (1 MiB by
// default); stay well below it
static const size_t kMaxPassthrough = 512 * 1024;

// A render that sends images through tmux holds the outer terminal's
// screen still (synchronized output) from its first passthrough to the end,
// so the mode resets after each passthrough are never drawn. The update is
// ended by our own last, tiny passthrough rather than left to tmux; only the
// reset after that one can still show.
static bool g_outer_sync_open = false;

static void flushPassthrough() {
  if (g_passthrough_batch.empty()) {
    return;
  }
  fputs("\033Ptmux;", stdout);
  if (g_passthrough_batching && !g_outer_sync_open) {
    fputs("\033\033[?2026h", stdout);
    g_outer_sync_open = true;
  }
  fwrite(g_passthrough_batch.data(), 1, g_passthrough_batch.size(), stdout);
  fputs("\033\\", stdout);
  g_passthrough_batch.clear();
}

static void writePassthrough(const std::string &payload) {
  std::string escaped;
  escaped.reserve(payload.size() + g_tmux_cursor.size() + 16);
  for (char c : g_tmux_cursor + payload) {
    if (c == '\033') {
      escaped += '\033';
    }
    escaped += c;
  }
  if (g_passthrough_batch.size() + escaped.size() > kMaxPassthrough) {
    flushPassthrough();
  }
  g_passthrough_batch += escaped;
  if (!g_passthrough_batching) {
    flushPassthrough();
  }
}

void KittyRenderer::beginPassthroughBatch() {
  g_passthrough_batching = g_tmux_passthrough;
}

void KittyRenderer::endPassthroughBatch() {
  flushPassthrough();
  if (g_outer_sync_open) {
    fputs("\033Ptmux;\033\033[?2026l\033\\", stdout);
    g_outer_sync_open = false;
  }
  g_passthrough_batching = false;
}

void KittyRenderer::writeCommand(const std::string &command) {
  if (g_tmux_passthrough) {
    writePassthrough(command);
  } else {
    fwrite(command.data(), 1, command.size(), stdout);
  }
}

void KittyRenderer::writeCommandf(const char *format, ...) {
  char small[512];
  va_list args;
  va_start(args, format);
  int n = vsnprintf(small, sizeof(small), format, args);
  va_end(args);
  if (n < 0) {
    return;
  }
  if ((size_t)n < sizeof(small)) {
    writeCommand(std::string(small, n));
    return;
  }
  std::string big(n + 1, '\0');
  va_start(args, format);
  vsnprintf(&big[0], big.size(), format, args);
  va_end(args);
  big.resize(n);
  writeCommand(big);
}

void KittyRenderer::moveCursor(int row, int col) {
  if (g_tmux_passthrough) {
    // tmux moves the outer cursor only when it next draws, and after every
    // passthrough it resets the outer terminal (DECSTBM), homing the cursor.
    // So the position has to travel inside each passthrough with the image
    // command itself, including every chunk of a chunked transmission.
    g_tmux_cursor = "\033[" + std::to_string(g_pane_top + row) + ";" +
                    std::to_string(g_pane_left + col) + "H";
  } else {
    printf("\033[%d;%dH", row, col);
  }
}

// Image IDs. Every brow6el process draws to the same terminal when several
// run in tmux panes, and Kitty image IDs are global to that terminal, so each
// process takes a random block of 2^12 IDs (one of 4095; 0 is never used).
// All IDs stay below 2^24 so a placeholder's colour can carry the whole ID:
//   base + 1, base + 2   the two double-buffered frames
//   base + 3             the dialog overlay
//   base + 16 ...        partial-update patches, cycling within the block
static const uint32_t kIdBlockBits = 12;
static const uint32_t kIdBits = 24;
static const uint32_t kIdMainOffset = 1;
static const uint32_t kIdAltOffset = 2;
static const uint32_t kIdOverlayOffset = 3;
static const uint32_t kIdFirstPatchOffset = 16;

static uint32_t imageIdBase() {
  static const uint32_t base = [] {
    std::random_device rd;
    uint32_t seed = rd() ^ ((uint32_t)getpid() * 2654435761u);
    uint32_t blocks = (1u << (kIdBits - kIdBlockBits)) - 1; // 4095
    return (1 + seed % blocks) << kIdBlockBits;
  }();
  return base;
}

static uint32_t nextPatchId(uint32_t id) {
  uint32_t offset = id - imageIdBase() + 1;
  if (offset >= (1u << kIdBlockBits)) {
    offset = kIdFirstPatchOffset;
  }
  return imageIdBase() + offset;
}

// Base frames sit below the patches; both stay below text (z < 0) and above
// cell backgrounds (z > -1073741824)
static const int kBaseZ = -1000;
// Past this many patches, the next update is a full frame that drops them all
static const size_t kMaxPatches = 64;

void KittyRenderer::setGlobalInstance(KittyRenderer* instance) {
  g_kitty_renderer_instance = instance;
}

KittyRenderer* KittyRenderer::getGlobalInstance() {
  return g_kitty_renderer_instance;
}

static std::string base64_encode(const unsigned char *data, size_t len) {
  static const char encoding_table[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string result;
  result.reserve(((len + 2) / 3) * 4);

  for (size_t i = 0; i < len; i += 3) {
    uint32_t octet_a = i < len ? data[i] : 0;
    uint32_t octet_b = i + 1 < len ? data[i + 1] : 0;
    uint32_t octet_c = i + 2 < len ? data[i + 2] : 0;
    uint32_t triple = (octet_a << 16) + (octet_b << 8) + octet_c;

    result.push_back(encoding_table[(triple >> 18) & 0x3F]);
    result.push_back(encoding_table[(triple >> 12) & 0x3F]);
    result.push_back(i + 1 < len ? encoding_table[(triple >> 6) & 0x3F] : '=');
    result.push_back(i + 2 < len ? encoding_table[triple & 0x3F] : '=');
  }

  return result;
}

static std::vector<unsigned char> compress_zlib(const unsigned char *data,
                                                 size_t len, size_t &out_len) {
  uLongf compressed_len = compressBound(len);
  std::vector<unsigned char> compressed(compressed_len);

  // Use Z_BEST_SPEED (1) instead of Z_BEST_COMPRESSION (9) for better performance
  // Trade-off: slightly larger but MUCH faster compression
  int ret = compress2(compressed.data(), &compressed_len, data, len,
                      Z_BEST_SPEED);
  if (ret != Z_OK) {
    out_len = 0;
    return {};
  }

  out_len = compressed_len;
  compressed.resize(compressed_len);
  return compressed;
}

KittyRenderer::KittyRenderer(int width, int height, int cell_width,
                             int cell_height)
    : width_(width), height_(height), cell_width_(cell_width),
      cell_height_(cell_height), tiled_rendering_enabled_(false),
      main_image_id_(0), alt_image_id_(0),
      use_alt_buffer_(false), last_rendered_height_(0) {
  next_patch_id_ = imageIdBase() + kIdFirstPatchOffset;
  // Set global instance for dialog cropping
  setGlobalInstance(this);
  
  // Hide terminal cursor
  printf("\033[?25l");
  fflush(stdout);
}

KittyRenderer::~KittyRenderer() {
  // Clear global instance
  if (g_kitty_renderer_instance == this) {
    setGlobalInstance(nullptr);
  }
  // Clean up - delete this process's images
  std::lock_guard<std::mutex> lock(g_terminal_mutex);
  deletePatches();
  reapRetiredImages(true);
  deleteOwnImages();
  reapSharedMemory(true);
  
  // Show terminal cursor again
  printf("\033[?25h");
  fflush(stdout);
}

std::mutex &KittyRenderer::getTerminalMutex() { return g_terminal_mutex; }

void KittyRenderer::render(const void *buffer, int width, int height,
                           bool hasAlpha,
                           const std::vector<CefRect> &dirtyRects) {
  if (!buffer) {
    return;
  }

  std::lock_guard<std::mutex> lock(g_terminal_mutex);

  const unsigned char *src_buffer = static_cast<const unsigned char *>(buffer);
  size_t buffer_size = width * height * 4;

  // Update dimensions if changed
  width_ = width;
  height_ = height;
  
  bool force_this_render = force_render_next_;
  
  if (force_render_next_) {
    force_render_next_ = false;
  }

  // Decide whether to render
  bool should_render = false;
  
  if (force_this_render || prev_buffer_.empty()) {
    // Always render on force or first frame
    should_render = true;
  } else if (!dirtyRects.empty()) {
    // CEF provided specific dirty rects - trust them
    should_render = true;
  } else {
    // CEF provided no dirty rects - do our own dirty detection
    // Compare entire buffer to detect actual changes
    // Note: In practice CEF always provides dirtyRects, but keep as defensive fallback
    bool buffer_changed = memcmp(src_buffer, prev_buffer_.data(), buffer_size) != 0;
    if (buffer_changed) {
      should_render = true;
    }
  }
  
  beginPassthroughBatch();
  reapRetiredImages(false);

  // A forced render (the extra repaints after every page load, or a redraw
  // after a dialog) needn't upload a whole frame: with placeholders,
  // pointing the cells at the images already uploaded repaints whatever text
  // covered them, and only the rows that changed since go up as a patch.
  // Over SSH this saves megabytes per page load.
  if (force_this_render && g_placeholders && main_image_id_ != 0 &&
      height == last_rendered_height_ && prev_buffer_.size() == buffer_size) {
    size_t row_bytes = (size_t)width * 4;
    int first = -1, last = -1;
    for (int row = 0; row < height; row++) {
      if (memcmp(src_buffer + row * row_bytes, prev_buffer_.data() + row * row_bytes,
                 row_bytes) != 0) {
        if (first < 0) {
          first = row;
        }
        last = row;
      }
    }
    printf("\033[?2026h");
    rewritePlaceholders();
    if (first >= 0 &&
        !renderPartial(src_buffer, width, height,
                       {CefRect(0, first, width, last - first + 1)})) {
      renderMonolithic(src_buffer, width, height);
    }
    endPassthroughBatch();
    printf("\033[?25l\033[?2026l");
    fflush(stdout);
    memcpy(prev_buffer_.data(), src_buffer, buffer_size);
    return;
  }

  if (should_render) {
    // Synchronized update: the terminal shows the frame's images all at once
    printf("\033[?2026h");
    if (force_this_render ||
        !renderPartial(src_buffer, width, height, dirtyRects)) {
      renderMonolithic(src_buffer, width, height);
    }
    // Keep the text cursor hidden: anything that showed it again would leave
    // it blinking at the top left, where every frame ends
    endPassthroughBatch();
    printf("\033[?25l\033[?2026l");
    fflush(stdout);
    
    // Store buffer ONLY when we actually rendered
    // This ensures we compare against the last RENDERED frame, not last received
    if (prev_buffer_.size() != buffer_size) {
      prev_buffer_.resize(buffer_size);
    }
    memcpy(prev_buffer_.data(), src_buffer, buffer_size);
  }
}

void KittyRenderer::renderCropped(int exclude_bottom_rows) {
  if (prev_buffer_.empty()) {
    return; // Nothing to render
  }
  
  // NOTE: Do NOT lock here - caller already holds the lock!
  // std::lock_guard<std::mutex> lock(g_terminal_mutex);
  
  // If exclude_bottom_rows is 0, render full frame
  if (exclude_bottom_rows <= 0) {
    renderMonolithic(prev_buffer_.data(), width_, height_);
    return;
  }
  
  // Calculate cropped height in pixels
  struct winsize w;
  ioctl(STDOUT_FILENO, TIOCGWINSZ, &w);
  int total_rows = w.ws_row;
  int visible_rows = total_rows - exclude_bottom_rows;
  
  if (visible_rows <= 0) {
    return; // Can't crop that much
  }
  
  // Calculate pixel height for visible area
  int pixels_per_row = height_ / total_rows;
  int cropped_pixel_height = visible_rows * pixels_per_row;
  
  if (cropped_pixel_height <= 0 || cropped_pixel_height > height_) {
    return;
  }
  
  // DON'T delete images - let renderMonolithic use double buffering to avoid flicker
  // The double buffer will smoothly replace the old image with the cropped one
  
  // Render cropped version (only top portion)
  // NOTE: renderMonolithic does NOT acquire lock, so this is safe
  renderMonolithic(prev_buffer_.data(), width_, cropped_pixel_height);
}

void KittyRenderer::clear() {
  std::lock_guard<std::mutex> lock(g_terminal_mutex);
  printf("\033[2J\033[H");
  deletePatches();
  reapRetiredImages(true);
  deleteOwnImages();
  fflush(stdout);
}

void KittyRenderer::deleteOwnImages() {
  // The frames and the overlay have fixed IDs. Patches belong to the live
  // renderer, which drops them under the terminal lock with its next full
  // frame (or in clear() and its destructor); touching its list from here,
  // possibly on another thread, would race with rendering.
  for (uint32_t offset : {kIdMainOffset, kIdAltOffset, kIdOverlayOffset}) {
    writeCommandf("\033_Ga=d,d=I,i=%u,q=2;\033\\", imageIdBase() + offset);
  }
}

void KittyRenderer::renderMonolithic(const unsigned char *buffer, int width,
                                     int height) {
  // Double buffering: alternate between two image IDs
  // This keeps old image visible while new one loads (no flicker)
  
  if (main_image_id_ == 0) {
    // First render: allocate both buffer IDs and clear screen
    main_image_id_ = imageIdBase() + kIdMainOffset;
    alt_image_id_ = imageIdBase() + kIdAltOffset;
    printf("\033[2J\033[H");
    fflush(stdout);
    last_rendered_height_ = height;
  }
  
  // With placeholders the new frame's placeholder grid overwrites every cell
  // it covers, so leftover text goes without clearing first; clearing would
  // blank the screen (and drop the old frame) until the new frame arrived,
  // which over SSH is long enough to see on every page load. Erase only what
  // lies below the grid, once it is drawn.
  bool erase_below = false;
  if (g_placeholders &&
      (force_clear_on_next_render_ || height != last_rendered_height_)) {
    force_clear_on_next_render_ = false;
    last_rendered_height_ = height;
    erase_below = true;
  }

  // Clear screen if forced (e.g., page navigation) or height changed
  if (force_clear_on_next_render_ || height != last_rendered_height_) {
    FILE* log = fopen("/tmp/kitty_render.log", "a");
    if (log) {
      fprintf(log, "[KITTY] FORCE CLEAR - force_flag=%d, height=%d, last_height=%d\n", 
              force_clear_on_next_render_, height, last_rendered_height_);
      fclose(log);
    }
    printf("\033[2J\033[H"); // Clear screen to remove old text/status bar
    // Screen clear also removes images, so delete image IDs to force recreation
    writeCommandf("\033_Ga=d,d=I,i=%u;\033\\", main_image_id_);
    writeCommandf("\033_Ga=d,d=I,i=%u;\033\\", alt_image_id_);
    fflush(stdout);
    deletePatches();
    force_clear_on_next_render_ = false;
    last_rendered_height_ = height;
    use_alt_buffer_ = false; // Reset to main buffer
  }
  
  // Toggle between buffers
  use_alt_buffer_ = !use_alt_buffer_;
  uint32_t current_id = use_alt_buffer_ ? alt_image_id_ : main_image_id_;
  uint32_t previous_id = use_alt_buffer_ ? main_image_id_ : alt_image_id_;
  
  // Transmit to current buffer (old buffer stays visible during transmission)
  moveCursor(1, 1);
  transmitImage(buffer, width, 0, 0, width, height, current_id, kBaseZ);
  if (g_placeholders) {
    // Point every cell at the new frame; inside the synchronized update this
    // swaps frames at once, and also repaints cells that text overwrote
    int rows = (height + cell_height_ - 1) / cell_height_;
    writePlaceholders(current_id, 0, 0, (width + cell_width_ - 1) / cell_width_,
                      rows);
    if (erase_below) {
      printf("\033[%d;1H\033[J", rows + 1);
    }
  }

  // The new frame covers everything: drop the previous frame and all patches
  retireImage(previous_id);
  deletePatches();

  // Move cursor to top-left
  printf("\033[H");
  fflush(stdout);
}

bool KittyRenderer::renderPartial(const unsigned char *buffer, int width,
                                  int height,
                                  const std::vector<CefRect> &dirtyRects) {
  // Patches need an up-to-date, full-height base frame underneath
  if (!g_kitty_partial_enabled || dirtyRects.empty() || main_image_id_ == 0 ||
      force_clear_on_next_render_ || height != last_rendered_height_ ||
      cell_width_ <= 0 || cell_height_ <= 0) {
    return false;
  }

  // Grow each dirty rect to whole cells so every patch is placed exactly on
  // the cell grid without scaling
  std::vector<Patch> rects;
  long long area = 0;
  for (const CefRect &r : dirtyRects) {
    int x0 = std::max(0, r.x) / cell_width_ * cell_width_;
    int y0 = std::max(0, r.y) / cell_height_ * cell_height_;
    int x1 = std::min(width, r.x + r.width);
    int y1 = std::min(height, r.y + r.height);
    x1 = std::min(width, (x1 + cell_width_ - 1) / cell_width_ * cell_width_);
    y1 = std::min(height, (y1 + cell_height_ - 1) / cell_height_ * cell_height_);
    if (x1 <= x0 || y1 <= y0) {
      continue;
    }
    rects.push_back({0, x0, y0, x1 - x0, y1 - y0});
    area += (long long)(x1 - x0) * (y1 - y0);
  }
  if (rects.empty()) {
    return true; // Nothing visible changed
  }

  // Large changes (scrolling, navigation) are cheaper as one full frame
  if (area * 2 > (long long)width * height ||
      patches_.size() + rects.size() > kMaxPatches) {
    return false;
  }

  // Send every patch before any placeholder text, so that through tmux they
  // all go in one passthrough
  for (Patch &p : rects) {
    p.id = next_patch_id_;
    next_patch_id_ = nextPatchId(next_patch_id_);
    moveCursor(p.y / cell_height_ + 1, p.x / cell_width_ + 1);
    transmitImage(buffer, width, p.x, p.y, p.w, p.h, p.id,
                  kBaseZ + ++next_patch_z_);
  }
  for (const Patch &p : rects) {
    if (g_placeholders) {
      writePlaceholders(p.id, p.x / cell_width_, p.y / cell_height_,
                        (p.w + cell_width_ - 1) / cell_width_,
                        (p.h + cell_height_ - 1) / cell_height_);
    }

    // Older patches hidden entirely under this one are no longer needed
    auto covered = [&p](const Patch &old) {
      return old.x >= p.x && old.y >= p.y && old.x + old.w <= p.x + p.w &&
             old.y + old.h <= p.y + p.h;
    };
    for (const Patch &old : patches_) {
      if (covered(old)) {
        retireImage(old.id);
      }
    }
    patches_.erase(std::remove_if(patches_.begin(), patches_.end(), covered),
                   patches_.end());
    patches_.push_back(p);
  }

  printf("\033[H");
  return true;
}

void KittyRenderer::rewritePlaceholders() {
  int cols = (width_ + cell_width_ - 1) / cell_width_;
  int rows = (height_ + cell_height_ - 1) / cell_height_;
  writePlaceholders(use_alt_buffer_ ? alt_image_id_ : main_image_id_, 0, 0,
                    cols, rows);
  // Oldest first, so newer patches end up on top as before
  for (const Patch &p : patches_) {
    writePlaceholders(p.id, p.x / cell_width_, p.y / cell_height_,
                      (p.w + cell_width_ - 1) / cell_width_,
                      (p.h + cell_height_ - 1) / cell_height_);
  }
  if (force_clear_on_next_render_) {
    force_clear_on_next_render_ = false;
    printf("\033[%d;1H\033[J", rows + 1);
  }
  printf("\033[H");
}

void KittyRenderer::deletePatches() {
  for (const Patch &p : patches_) {
    retireImage(p.id);
  }
  patches_.clear();
  next_patch_z_ = 0;
}

void KittyRenderer::retireImage(uint32_t image_id) {
  if (g_tmux_passthrough && g_placeholders) {
    retired_images_.push_back({image_id, std::chrono::steady_clock::now()});
  } else {
    writeCommandf("\033_Ga=d,d=I,i=%u,q=2;\033\\", image_id);
  }
}

void KittyRenderer::reapRetiredImages(bool all) {
  // Long enough for tmux to have redrawn the cells that pointed at them
  const auto min_age = std::chrono::milliseconds(150);
  auto now = std::chrono::steady_clock::now();
  auto keep = std::remove_if(
      retired_images_.begin(), retired_images_.end(),
      [&](const RetiredImage &r) {
        if (!all && now - r.retired < min_age) {
          return false;
        }
        writeCommandf("\033_Ga=d,d=I,i=%u,q=2;\033\\", r.id);
        return true;
      });
  retired_images_.erase(keep, retired_images_.end());
}

void KittyRenderer::transmitImage(const unsigned char *buffer, int stride,
                                  int x, int y, int width, int height,
                                  uint32_t image_id, int z_index) {
  if (width <= 0 || height <= 0)
    return;

  // The ID is in use again (double buffering alternates two IDs), so a
  // pending delete of its old picture would now delete this one
  retired_images_.erase(
      std::remove_if(retired_images_.begin(), retired_images_.end(),
                     [image_id](const RetiredImage &r) { return r.id == image_id; }),
      retired_images_.end());

  // Calculate number of columns and rows
  int cols = (width + cell_width_ - 1) / cell_width_;
  int rows = (height + cell_height_ - 1) / cell_height_;

  if (g_kitty_shm_enabled &&
      transmitImageShm(buffer, stride, x, y, width, height, cols, rows,
                       image_id, z_index)) {
    return;
  }

  // With placeholders the terminal fits the image into its cells keeping the
  // aspect ratio, so pad it to whole cells (black) to keep it pixel-aligned
  int src_width = width, src_height = height;
  if (g_placeholders) {
    width = cols * cell_width_;
    height = rows * cell_height_;
  }

  // Convert BGRA to RGB (skip alpha channel to reduce bandwidth by 25%)
  size_t rgb_size = (size_t)width * height * 3;
  std::vector<unsigned char> rgb_buffer(rgb_size, 0);
  
  // Optimized BGRA->RGB conversion
  for (int row = 0; row < src_height; row++) {
    const unsigned char *src = buffer + ((size_t)(y + row) * stride + x) * 4;
    unsigned char *dst = rgb_buffer.data() + (size_t)row * width * 3;
    for (int i = 0; i < src_width; i++, dst += 3) {
      dst[0] = src[i * 4 + 2]; // R
      dst[1] = src[i * 4 + 1]; // G
      dst[2] = src[i * 4 + 0]; // B
      // Skip alpha channel (src[i * 4 + 3])
    }
  }

  // Compress at the fastest zlib level: pages are mostly flat colour, so
  // this shrinks a frame several times over for a few ms of CPU. Send raw
  // RGB if compression fails or doesn't help.
  std::string encoded;
  const char *compression = "";
  if (g_kitty_zlib_enabled) {
    size_t compressed_len = 0;
    std::vector<unsigned char> compressed =
        compress_zlib(rgb_buffer.data(), rgb_size, compressed_len);
    if (compressed_len > 0 && compressed_len < rgb_size) {
      encoded = base64_encode(compressed.data(), compressed_len);
      compression = "o=z,";
    }
  }
  if (encoded.empty()) {
    encoded = base64_encode(rgb_buffer.data(), rgb_size);
  }

  // Transmit in larger chunks for better performance (reduce protocol overhead)
  const size_t chunk_size = 16384;  // 16KB chunks instead of 4KB
  size_t offset = 0;
  bool first_chunk = true;

  while (offset < encoded.length()) {
    size_t len = std::min(chunk_size, encoded.length() - offset);
    std::string chunk = encoded.substr(offset, len);
    offset += len;
    bool last_chunk = (offset >= encoded.length());

    if (first_chunk) {
      // First chunk carries the metadata
      // a=T: transmit and display (replaces existing image with same ID)
      // f=24: RGB format (no alpha channel = 25% less bandwidth)
      // o=z: payload is zlib-compressed (omitted when sent raw)
      // s=width, v=height: image dimensions
      // c=cols, r=rows: display size in cells
      // i=image_id: image identifier (reused to replace atomically)
      // z<0: below text layer (dialogs appear on top)
      // C=1: leave the cursor where it is
      // m=1/0: more chunks follow
      // q=2: quiet mode (no responses)
      // U=1: virtual placement, shown only where placeholders are printed
      if (g_placeholders) {
        writeCommandf("\033_Ga=T,U=1,f=24,%ss=%d,v=%d,c=%d,r=%d,i=%u,m=%d,q=2;%s\033\\",
                      compression, width, height, cols, rows, image_id,
                      last_chunk ? 0 : 1, chunk.c_str());
      } else {
        writeCommandf("\033_Ga=T,f=24,%ss=%d,v=%d,c=%d,r=%d,i=%u,z=%d,C=1,m=%d,q=2;%s\033\\",
                      compression, width, height, cols, rows, image_id,
                      z_index, last_chunk ? 0 : 1, chunk.c_str());
      }
      first_chunk = false;
    } else {
      // Subsequent chunks only have m flag and data
      writeCommandf("\033_Gm=%d;%s\033\\", last_chunk ? 0 : 1, chunk.c_str());
    }
  }
  
  // Ensure all image data is flushed to terminal
  fflush(stdout);
}

bool KittyRenderer::transmitImageShm(const unsigned char *buffer, int stride,
                                     int x, int y, int width, int height,
                                     int cols, int rows, uint32_t image_id,
                                     int z_index) {
  reapSharedMemory(false);

  // POSIX shm names are limited to 31 characters on macOS
  char name[32];
  snprintf(name, sizeof(name), "/b6el-%d-%u", (int)getpid(), shm_counter_++);

  // Pad to whole cells for placeholders (see transmitImage)
  int src_width = width, src_height = height;
  if (g_placeholders) {
    width = cols * cell_width_;
    height = rows * cell_height_;
  }

  size_t size = (size_t)width * height * 4;
  int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
  if (fd < 0) {
    return false;
  }
  if (ftruncate(fd, size) != 0) {
    close(fd);
    shm_unlink(name);
    return false;
  }
  void *map = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  if (map == MAP_FAILED) {
    shm_unlink(name);
    return false;
  }

  // CEF gives BGRA; Kitty's f=32 is RGBA. Force opaque alpha so transparent
  // page regions don't show the terminal background through.
  // ftruncate zero-fills, so padding stays black (alpha 0 is fine there)
  for (int row = 0; row < src_height; row++) {
    const uint32_t *src = reinterpret_cast<const uint32_t *>(buffer) +
                          (size_t)(y + row) * stride + x;
    uint32_t *dst = static_cast<uint32_t *>(map) + (size_t)row * width;
    for (int i = 0; i < src_width; i++) {
      uint32_t p = src[i]; // little-endian: 0xAARRGGBB
      *dst++ = 0xFF000000u | ((p & 0x000000FFu) << 16) | (p & 0x0000FF00u) |
               ((p & 0x00FF0000u) >> 16);
    }
  }
  munmap(map, size);

  std::string encoded =
      base64_encode(reinterpret_cast<const unsigned char *>(name), strlen(name));

  // t=s: terminal reads the pixels from shared memory, then unlinks it.
  // S= gives the exact size since macOS rounds shm objects up to a page.
  if (g_placeholders) {
    writeCommandf("\033_Ga=T,U=1,t=s,f=32,s=%d,v=%d,S=%zu,c=%d,r=%d,i=%u,q=2;%s\033\\",
                  width, height, size, cols, rows, image_id, encoded.c_str());
  } else {
    writeCommandf("\033_Ga=T,t=s,f=32,s=%d,v=%d,S=%zu,c=%d,r=%d,i=%u,z=%d,C=1,q=2;%s\033\\",
                  width, height, size, cols, rows, image_id, z_index,
                  encoded.c_str());
  }

  pending_shm_.push_back({name, std::chrono::steady_clock::now()});
  return true;
}

void KittyRenderer::reapSharedMemory(bool all) {
  // Give the terminal a generous window to read each frame before unlinking
  // it ourselves; shm_unlink on an already-consumed name is a harmless ENOENT.
  const auto max_age = std::chrono::seconds(2);
  const size_t max_pending = 256;
  auto now = std::chrono::steady_clock::now();
  while (!pending_shm_.empty() &&
         (all || pending_shm_.size() > max_pending ||
          now - pending_shm_.front().created > max_age)) {
    shm_unlink(pending_shm_.front().name.c_str());
    pending_shm_.pop_front();
  }
}

// Static helper to draw dialog background overlay
void KittyRenderer::drawDialogOverlay(int start_row, int num_rows, uint32_t rgba_color) {
  // Get terminal dimensions
  struct winsize w;
  ioctl(STDOUT_FILENO, TIOCGWINSZ, &w);
  
  int term_width_px = w.ws_xpixel;
  int term_height_px = w.ws_ypixel;
  int cell_width = term_width_px / w.ws_col;
  int cell_height = term_height_px / w.ws_row;
  
  // Calculate overlay dimensions
  int overlay_width = term_width_px;
  int overlay_height = num_rows * cell_height;
  int overlay_y = (start_row - 1) * cell_height;
  
  // Create solid color buffer
  std::vector<unsigned char> buffer(overlay_width * overlay_height * 4);
  unsigned char r = (rgba_color >> 24) & 0xFF;
  unsigned char g = (rgba_color >> 16) & 0xFF;
  unsigned char b = (rgba_color >> 8) & 0xFF;
  unsigned char a = rgba_color & 0xFF;
  
  for (size_t i = 0; i < buffer.size(); i += 4) {
    buffer[i + 0] = r;
    buffer[i + 1] = g;
    buffer[i + 2] = b;
    buffer[i + 3] = a;
  }
  
  // Compress with zlib
  std::vector<unsigned char> compressed(compressBound(buffer.size()));
  uLongf compressed_size = compressed.size();
  compress2(compressed.data(), &compressed_size, buffer.data(), buffer.size(), Z_BEST_COMPRESSION);
  compressed.resize(compressed_size);
  
  // Base64 encode
  static const char base64_chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string encoded;
  encoded.reserve((compressed_size * 4 + 2) / 3);
  
  for (size_t i = 0; i < compressed_size; i += 3) {
    uint32_t n = compressed[i] << 16;
    if (i + 1 < compressed_size) n |= compressed[i + 1] << 8;
    if (i + 2 < compressed_size) n |= compressed[i + 2];
    
    encoded.push_back(base64_chars[(n >> 18) & 63]);
    encoded.push_back(base64_chars[(n >> 12) & 63]);
    encoded.push_back(i + 1 < compressed_size ? base64_chars[(n >> 6) & 63] : '=');
    encoded.push_back(i + 2 < compressed_size ? base64_chars[n & 63] : '=');
  }
  
  // Calculate display size in cells
  int cols = w.ws_col;
  int rows = num_rows;
  
  // Transmit in chunks (4096 byte limit per transmission)
  const size_t chunk_size = 4096;
  size_t offset = 0;
  bool first_chunk = true;
  const uint32_t overlay_id = imageIdBase() + kIdOverlayOffset;
  
  while (offset < encoded.size()) {
    size_t remaining = encoded.size() - offset;
    size_t current_chunk_size = std::min(chunk_size, remaining);
    std::string chunk = encoded.substr(offset, current_chunk_size);
    offset += current_chunk_size;
    bool last_chunk = (offset >= encoded.size());
    
    if (first_chunk) {
      // First chunk: include all metadata and z=2 for above webpage (NO compression)
      writeCommandf("\033_Ga=T,f=24,s=%d,v=%d,c=%d,r=%d,i=%u,z=2,m=%d,q=2;%s\033\\",
             overlay_width, overlay_height, cols, rows, overlay_id, last_chunk ? 0 : 1, chunk.c_str());
      first_chunk = false;
    } else {
      writeCommandf("\033_Gm=%d;%s\033\\", last_chunk ? 0 : 1, chunk.c_str());
    }
  }
  
  fflush(stdout);
}
