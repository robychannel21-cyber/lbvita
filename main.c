#include <psp2/display.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/ctrl.h>
#include <taihen.h>

static SceUID hook_id = -1;
static tai_hook_ref_t hook_ref;

/* Catatan diagnosa ke ux0:data/lbvita.txt */
static void lognum(const char *t, unsigned v) {
  char b[32]; int n = 0;
  while (*t) b[n++] = *t++;
  for (int s = 28; s >= 0; s -= 4) b[n++] = "0123456789ABCDEF"[(v >> s) & 15];
  b[n++] = '\n';
  SceUID fd = sceIoOpen("ux0:data/lbvita.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
  if (fd >= 0) { sceIoWrite(fd, b, n); sceIoClose(fd); }
}

/* Data contoh. Nanti diganti data posisi dari memori game. */
static const char *riders[21] = {
  "MAQ","ROS","PED","LOR","BRD","ESA","DOV","ESP","IAN","SMI","HER",
  "RED","HAY","PIR","AOH","PAR","LAV","EDW","BAR","FAB","DIM"};

/* Font 5x7, per kolom: 0-9 lalu A-Z */
static const unsigned char font[36][5] = {
 {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},{0x42,0x61,0x51,0x49,0x46},
 {0x21,0x41,0x45,0x4B,0x31},{0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},
 {0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},{0x36,0x49,0x49,0x49,0x36},
 {0x06,0x49,0x49,0x29,0x1E},
 {0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
 {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},
 {0x3E,0x41,0x49,0x49,0x7A},{0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},
 {0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},{0x7F,0x40,0x40,0x40,0x40},
 {0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
 {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},
 {0x46,0x49,0x49,0x49,0x31},{0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},
 {0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},{0x63,0x14,0x08,0x14,0x63},
 {0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43}};

/* Koordinat dasar 960x544, diskalakan ke resolusi framebuffer game */
static void rect(const SceDisplayFrameBuf *f, int x, int y, int w, int h, unsigned int c) {
  unsigned int *p = (unsigned int *)f->base;
  int x1 = (x + w) * (int)f->width / 960, y1 = (y + h) * (int)f->height / 544;
  for (int j = y * (int)f->height / 544; j < y1; j++)
    for (int i = x * (int)f->width / 960; i < x1; i++)
      p[j * f->pitch + i] = c;
}

static void text(const SceDisplayFrameBuf *f, int x, int y, const char *s, unsigned int c) {
  for (; *s; s++, x += 12) {
    int g = (*s >= '0' && *s <= '9') ? *s - '0' : (*s >= 'A' && *s <= 'Z') ? *s - 'A' + 10 : -1;
    if (g < 0) continue;
    for (int col = 0; col < 5; col++)
      for (int row = 0; row < 7; row++)
        if (font[g][col] & (1 << row)) rect(f, x + col * 2, y + row * 2, 2, 2, c);
  }
}

/* Dua buffer milik plugin, dipakai bergantian */
#define BUF_SIZE 0x240000
static void *bufs[2];
static int cur;

static void alloc_bufs(void) {
  for (int i = 0; i < 2; i++) {
    SceUID id = sceKernelAllocMemBlock("lbbuf", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, BUF_SIZE, NULL);
    lognum("alloc=", (unsigned)id);
    if (id >= 0) sceKernelGetMemBlockBase(id, &bufs[i]);
  }
}

/* Tekan SELECT saat balapan: cari teks "23/23" dan "Pos. <angka>" di memori game */
static int hits;

static void scan(const unsigned char *p, unsigned size) {
  for (unsigned i = 0; i + 64 < size && hits < 40; i++) {
    int step = 0;
    for (int st = 1; st <= 4 && !step; st *= 2) { /* ASCII, UTF-16, UTF-32 */
      if (i + 5 * st >= size) break;
      unsigned char c0 = p[i], c1 = p[i+st], c2 = p[i+2*st], c3 = p[i+3*st], c4 = p[i+4*st];
      if (c0 == '2' && c1 == '3' && c2 == '/' && c3 == '2' && c4 == '3') step = st;
      if (c0 == 'P' && c1 == 'o' && c2 == 's' && c3 == '.' && c4 == ' ' &&
          i + 6 * st < size && p[i+5*st] >= '0' && p[i+5*st] <= '9') step = st;
    }
    if (!step) continue;
    char text[25];
    for (int k = 0; k < 24; k++) {
      int j = (int)i + (k - 8) * step;
      if (j >= (int)size) j = -1;
      unsigned char c = j >= 0 ? p[j] : 0;
      text[k] = (c >= 32 && c < 127) ? c : '.';
    }
    text[24] = 0;
    lognum(text, (unsigned)(p + i));
    hits++;
  }
}

static void scan_all(void) {
  unsigned a = 0x81000000;
  hits = 0;
  lognum("scan_mulai=", 0);
  while (a < 0x90000000 && hits < 40) {
    SceKernelMemBlockInfo info;
    info.size = sizeof(info);
    if (sceKernelGetMemBlockInfoByAddr((void *)a, &info) >= 0 && info.mappedSize) {
      unsigned base = (unsigned)info.mappedBase;
      lognum("blok=", base);
      lognum("ukuran=", info.mappedSize);
      scan((const unsigned char *)base, info.mappedSize);
      if (base + info.mappedSize > a) { a = (base + info.mappedSize + 0xFFF) & ~0xFFFu; continue; }
    }
    a += 0x1000;
  }
  /* cadangan: segmen data eboot, bila daftar blok tidak didukung emulator */
  scan((const unsigned char *)0x82670000, 0x17EF14);
  lognum("scan_selesai=", hits);
}

static int on_frame(const SceDisplayFrameBuf *f, int sync) {
  static unsigned prev;
  SceCtrlData pad;
  if (sceCtrlPeekBufferPositive(0, &pad, 1) > 0) {
    if ((pad.buttons & SCE_CTRL_SELECT) && !(prev & SCE_CTRL_SELECT)) scan_all();
    prev = pad.buttons;
  }
  static int once;
  if (!once && f) {
    once = 1;
    lognum("base=", (unsigned)f->base);
    lognum("width=", f->width);
    lognum("format=", f->pixelformat);
  }
  SceDisplayFrameBuf out;
  unsigned size = (f && f->base) ? f->pitch * f->height * 4 : 0;
  if (size && size <= BUF_SIZE && bufs[0] && bufs[1]) {
    cur ^= 1;
    sceClibMemcpy(bufs[cur], f->base, size);
    out = *f;
    out.base = bufs[cur];
    f = &out;
    rect(f, 24, 28, 76, 24, 0xFFEEEEEE);
    text(f, 27, 33, "MOTOGP", 0xFF3C0DB0);
    rect(f, 106, 28, 154, 24, 0xFFEEEEEE);
    text(f, 111, 33, "7 LAPS TO GO", 0xFF111111);
    for (int i = 0; i < 21; i++) {
      int y = 60 + i * 21, n = i + 1;
      char num[3] = {0, 0, 0};
      if (n < 10) num[0] = '0' + n;
      else { num[0] = '0' + n / 10; num[1] = '0' + n % 10; }
      rect(f, 24, y, 32, 19, 0xFF666666);                    /* warna ABGR */
      rect(f, 59, y, 70, 19, i == 0 ? 0xFFEEEEEE : 0xFF2A2A2A);
      text(f, n < 10 ? 35 : 29, y + 3, num, 0xFFFFFFFF);
      text(f, 67, y + 3, riders[i], i == 0 ? 0xFF111111 : 0xFFFFFFFF);
    }
  }
  return TAI_CONTINUE(int, hook_ref, f, sync);
}

void _start() __attribute__((weak, alias("module_start")));
int module_start(SceSize argc, const void *args) {
  alloc_bufs();
  hook_id = taiHookFunctionImport(&hook_ref, "Launcher_PSVITA_WithSymbol", TAI_ANY_LIBRARY,
                                  0x7A410B64 /* sceDisplaySetFrameBuf */, on_frame);
  lognum("hook=", (unsigned)hook_id);
  return SCE_KERNEL_START_SUCCESS;
}
int module_stop(SceSize argc, const void *args) {
  if (hook_id >= 0) taiHookRelease(hook_id, hook_ref);
  return SCE_KERNEL_STOP_SUCCESS;
}
