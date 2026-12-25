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

static int show; /* HUD awalnya tersembunyi, SELECT untuk tampil */

/* Objek status pembalap: word pertama = vtable, +0x08 id, +0x28 posisi (mulai 0) */
#define RIDER_VT 0x825FAC0Cu
static const unsigned *riders[40];
static int nriders;

static void find_riders(void) {
  SceKernelMemBlockInfo info;
  info.size = sizeof(info);
  nriders = 0;
  if (sceKernelGetMemBlockInfoByAddr((void *)0x88000000, &info) < 0) return;
  const unsigned *p = (const unsigned *)info.mappedBase;
  for (unsigned i = 0; i + 16 < info.mappedSize / 4 && nriders < 40; i++) {
    if (p[i] != RIDER_VT || p[i + 10] >= 40) continue;
    riders[nriders++] = p + i;
    lognum("objek=", (unsigned)(p + i));
    for (int k = 2; k < 13; k++) lognum(" w=", p[i + k]);
  }
  lognum("jumlah=", nriders);
}

static int on_frame(const SceDisplayFrameBuf *f, int sync) {
  static unsigned prev;
  SceCtrlData pad;
  if (sceCtrlPeekBufferPositive(0, &pad, 1) > 0) {
    if ((pad.buttons & SCE_CTRL_SELECT) && !(prev & SCE_CTRL_SELECT)) {
      show = !show;
      if (show) find_riders();
    }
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
  if (show && size && size <= BUF_SIZE && bufs[0] && bufs[1]) {
    cur ^= 1;
    sceClibMemcpy(bufs[cur], f->base, size);
    out = *f;
    out.base = bufs[cur];
    f = &out;
    rect(f, 24, 28, 76, 24, 0xFFEEEEEE);
    text(f, 27, 33, "MOTOGP", 0xFF3C0DB0);
    int row = 0;
    for (int pos = 0; pos < 40 && row < 22; pos++) {
      for (int r = 0; r < nriders; r++) {
        const unsigned *o = riders[r];
        if (o[0] != RIDER_VT || o[10] != (unsigned)pos) continue;
        int y = 60 + row * 21, n = pos + 1, id = o[2] % 100;
        char num[3] = {0, 0, 0}, name[4] = {'R', '0' + id / 10, '0' + id % 10, 0};
        if (n < 10) num[0] = '0' + n;
        else { num[0] = '0' + n / 10; num[1] = '0' + n % 10; }
        rect(f, 24, y, 32, 19, 0xFF666666);
        rect(f, 59, y, 70, 19, pos == 0 ? 0xFFEEEEEE : 0xFF2A2A2A);
        text(f, n < 10 ? 35 : 29, y + 3, num, 0xFFFFFFFF);
        text(f, 67, y + 3, name, pos == 0 ? 0xFF111111 : 0xFFFFFFFF);
        row++;
        break;
      }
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
