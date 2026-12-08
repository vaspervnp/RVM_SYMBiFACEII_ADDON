/*
 * harness.c - loads sf2.dll / sf2.so into a fake RVM machine and checks the SYMBiFACE II:
 * the I/O and reset hook chains, the IDE drive (IDENTIFY, LBA and CHS reads and writes,
 * multi-sector transfers, errors, reset, master/slave), a new FAT16 image, the RTC, the PS/2
 * mouse, the 512K RAM and the 512K ROM.
 *   harness <path to sf2.dll or sf2.so> [<scratch folder>]
 */
#ifdef _WIN32
#include <windows.h>
#define LOADLIB(p) (void *)LoadLibraryA(p)
#define GETSYM(h, n) (void *)GetProcAddress((HMODULE)(h), n)
#else
#include <dlfcn.h>
#define LOADLIB(p) dlopen(p, RTLD_NOW)
#define GETSYM(h, n) dlsym(h, n)
#endif
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

typedef struct { int z80, bankW, ram, bank, ramD, bankD, gate, romSel, pal, reset, mapper, inF, outF, tag; } sf2Offsets;
typedef u8 (*z80in)(void *z, u16 port);
typedef void (*z80out)(void *z, u16 port, u8 v);
typedef void (*mReset)(void *m, u32 hard);

/* Fake RVM structs: only the fields the library touches, at RVM 2.x's offsets */
typedef struct { u8 pad[0x60]; z80in in; z80out outF; u8 pad2[0xA8 - 0x70]; void *tag; } fakeZ80;
typedef void (*mAction)(void *m);
typedef struct {
  u8 pad[0x10]; mReset reset; u8 pad2[0x98 - 0x18]; fakeZ80 *z80;
  mAction mapper;
  u8 **bankW, **ram, **bank, **ramD, **bankD;
  u8 gate, romSel, pal;
} fakeMachine;

static void *(*Create)(void);
static int (*Attach)(void *, void *, const sf2Offsets *);
static u32 (*SetImage)(void *, int, const char *, char *, int);
static int (*CreateImage)(const char *, int, char *, int);
static u8 *(*RtcRam)(void *);
static double (*GetRtcOffset)(void *);
static void (*MouseMove)(void *, double, double);
static void (*MouseButton)(void *, int, int);
static void (*MouseWheel)(void *, int);
static void (*MouseEnable)(void *, int);
static void (*SetRam)(void *, int);
static u8 *(*Rom)(void *);
static u32 (*RomUsed)(void *);
static void (*RomSlots)(void *, u32, u32);
static void (*ClearRom)(void *, int);
static int (*LoadRom)(void *, int, const char *, char *, int);
static u32 (*GetState)(void *);
static void (*SetState)(void *, u32);

static int fails = 0, checks = 0;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static u16 lastPrevIn, lastPrevOut;
static u8 lastPrevOutV;
static int prevResets;
static u8 prevIn(void *z, u16 p) { (void)z; lastPrevIn = p; return 0x5A; }
static void prevOut(void *z, u16 p, u8 v) { (void)z; lastPrevOut = p; lastPrevOutV = v; }
static void prevReset(void *m, u32 h) { (void)m; (void)h; prevResets++; }

static fakeZ80 z;
static fakeMachine m;
/* RVM's memory: 128K, the OS ROM and BASIC */
static u8 mem[8][0x4000], memD[8][0x4000], osRom[0x4000], basic[0x4000];
static u8 *bW[4], *bR[4], *bD[4], *rams[8], *ramDs[8];
static int is6128;
static void stockMapper(void *vm) {
  fakeMachine *k = (fakeMachine *)vm;
  static const u8 lay[8][4] = {{0,1,2,3},{0,1,2,7},{4,5,6,7},{0,3,2,7},{0,4,2,3},{0,5,2,3},{0,6,2,3},{0,7,2,3}};
  for (int s = 0; s < 4; s++) {
    if (!is6128 && s == 1) continue; /* a 464 never moves &4000 */
    int n = is6128 ? lay[k->pal & 7][s] : s;
    bW[s] = bR[s] = mem[n];
    bD[s] = memD[n];
  }
  if (!(k->gate & 4)) bR[0] = osRom;
  if (!(k->gate & 8)) bR[3] = basic;
}
static void prevOut2(void *vz, u16 p, u8 v) {
  fakeMachine *k = (fakeMachine *)((fakeZ80 *)vz)->tag;
  if (!(p & 0x2000)) { k->romSel = v; k->mapper(k); }
  if (!(p & 0x8000) && (p & 0x4000)) {
    if ((v & 0xC0) == 0x80) { k->gate = v; k->mapper(k); }
    if ((v & 0xC0) == 0xC0 && is6128) { k->pal = v; k->mapper(k); }
  }
}
/* another RAM expansion that hooks on top of the board and owns &4000 */
static mAction topPrev;
static u8 other[0x4000];
static void otherMapper(void *vm) { topPrev(vm); bW[1] = bR[1] = other; }
static u8 pk(u16 a) { return bR[a >> 14][a & 0x3FFF]; }
static void po(u16 a, u8 v) { bW[a >> 14][a & 0x3FFF] = v; }

static u8 in(u16 p) { return z.in(&z, p); }
static void out(u16 p, u8 v) { z.outF(&z, p, v); }

static u8 status(void) { return in(0xFD0F); }
static void lba(u32 l, int unit) {
  out(0xFD0E, (u8)(0xE0 | unit << 4 | ((l >> 24) & 15)));
  out(0xFD0B, (u8)l);
  out(0xFD0C, (u8)(l >> 8));
  out(0xFD0D, (u8)(l >> 16));
}
static void read_data(u8 *b, int n) { for (int i = 0; i < n; i++) b[i] = in(0xFD08); }
static void write_data(const u8 *b, int n) { for (int i = 0; i < n; i++) out(0xFD08, b[i]); }
static int bcd(u8 v) { return (v >> 4) * 10 + (v & 15); }
static u8 rtc(u8 r) { out(0xFD15, r); return in(0xFD14); }
static void rtcw(u8 r, u8 v) { out(0xFD15, r); out(0xFD14, v); }

int main(int argc, char **argv) {
  if (argc < 2) { printf("usage: harness <sf2 library> [<scratch folder>]\n"); return 2; }
  void *lib = LOADLIB(argv[1]);
  if (!lib) { printf("cannot load %s\n", argv[1]); return 2; }
  const char *dir = argc > 2 ? argv[2] : ".";
  *(void **)&Create = GETSYM(lib, "sf2Create");
  *(void **)&Attach = GETSYM(lib, "sf2Attach");
  *(void **)&SetImage = GETSYM(lib, "sf2SetImage");
  *(void **)&CreateImage = GETSYM(lib, "sf2CreateImage");
  *(void **)&RtcRam = GETSYM(lib, "sf2RtcRam");
  *(void **)&GetRtcOffset = GETSYM(lib, "sf2GetRtcOffset");
  *(void **)&MouseMove = GETSYM(lib, "sf2MouseMove");
  *(void **)&MouseButton = GETSYM(lib, "sf2MouseButton");
  *(void **)&MouseWheel = GETSYM(lib, "sf2MouseWheel");
  *(void **)&MouseEnable = GETSYM(lib, "sf2MouseEnable");
  *(void **)&SetRam = GETSYM(lib, "sf2SetRam");
  *(void **)&Rom = GETSYM(lib, "sf2Rom");
  *(void **)&RomUsed = GETSYM(lib, "sf2RomUsed");
  *(void **)&RomSlots = GETSYM(lib, "sf2RomSlots");
  *(void **)&ClearRom = GETSYM(lib, "sf2ClearRom");
  *(void **)&LoadRom = GETSYM(lib, "sf2LoadRom");
  *(void **)&GetState = GETSYM(lib, "sf2GetState");
  *(void **)&SetState = GETSYM(lib, "sf2SetState");
  if (!SetRam || !Rom || !RomUsed || !RomSlots || !ClearRom || !LoadRom || !GetState || !SetState) { printf("missing exports\n"); return 2; }
  if (!Create || !Attach || !SetImage || !CreateImage || !RtcRam || !MouseMove) { printf("missing exports\n"); return 2; }

  /* --- hooks */
  z.in = prevIn;
  z.outF = prevOut;
  z.tag = &m;
  m.z80 = &z;
  m.reset = prevReset;
  for (int i = 0; i < 8; i++) { rams[i] = mem[i]; ramDs[i] = memD[i]; }
  m.bankW = bW; m.bank = bR; m.bankD = bD; m.ram = rams; m.ramD = ramDs;
  m.mapper = stockMapper;
  is6128 = 1;
  stockMapper(&m);
#define OFF(f) (int)offsetof(fakeMachine, f)
  sf2Offsets o = { 0x98, OFF(bankW), OFF(ram), OFF(bank), OFF(ramD), OFF(bankD), OFF(gate), OFF(romSel), OFF(pal),
                   0x10, OFF(mapper), 0x60, 0x68, 0xA8 };
  void *c = Create();
  CHECK(c != NULL, "create");
  CHECK(Attach(c, &m, &o) == 1, "attach");
  CHECK(Attach(c, &m, &o) == 1 && z.in != prevIn, "attach again keeps the hooks");
  CHECK(in(0xBC00) == 0x5A && lastPrevIn == 0xBC00, "other ports go to the previous IN handler");
  out(0x7F00, 0x8D);
  CHECK(lastPrevOut == 0x7F00 && lastPrevOutV == 0x8D, "other ports go to the previous OUT handler");
  lastPrevOut = 0;
  out(0xFD15, 0x20);
  CHECK(lastPrevOut == 0, "board ports stop at the board");
  CHECK(in(0xFD13) == 0x5A, "unused board ports go on");
  m.reset(&m, 0);
  CHECK(prevResets == 1, "reset chains on");

  /* --- no drives */
  CHECK(status() == 0xFF, "no drives: status floats high (%02X)", status());

  /* --- a new image */
  char path[1024], path2[1024], err[256];
  snprintf(path, sizeof path, "%s/sf2test.img", dir);
  snprintf(path2, sizeof path2, "%s/sf2test2.img", dir);
  remove(path);
  remove(path2);
  CHECK(CreateImage(path, 32, err, 256) == 1, "create image: %s", err);
  u32 n = SetImage(c, 0, path, err, 256);
  CHECK(n == 32 * 2048, "master sectors %u", n);
  CHECK(status() == 0x50, "master ready (%02X)", status());

  /* IDENTIFY */
  u8 b[512 * 4];
  out(0xFD0E, 0xA0);
  out(0xFD0F, 0xEC);
  CHECK(status() == 0x58, "identify: DRQ (%02X)", status());
  read_data(b, 512);
  CHECK(status() == 0x50, "identify: done (%02X)", status());
  u32 cap = (u32)(b[120] | b[121] << 8 | b[122] << 16 | b[123] << 24);
  CHECK(cap == n, "identify: LBA capacity %u", cap);
  char model[41];
  for (int i = 0; i < 20; i++) { model[i * 2] = (char)b[54 + i * 2 + 1]; model[i * 2 + 1] = (char)b[54 + i * 2]; }
  model[40] = 0;
  CHECK(!strncmp(model, "RVM SYMBiFACE II HDD ", 21), "identify: model '%s'", model);
  CHECK((b[99] & 2) != 0, "identify: LBA supported");
  int cyl = b[2] | b[3] << 8, heads = b[6], spt = b[12];
  CHECK(heads == 16 && spt == 63 && cyl == (int)(n / (16 * 63)), "identify: geometry %d/%d/%d", cyl, heads, spt);

  /* MBR */
  lba(0, 0);
  out(0xFD0A, 1);
  out(0xFD0F, 0x20);
  CHECK(status() == 0x58, "read MBR: DRQ");
  read_data(b, 512);
  CHECK(b[510] == 0x55 && b[511] == 0xAA && b[446 + 4] == 0x06, "MBR: FAT16 partition");
  u32 pstart = (u32)(b[454] | b[455] << 8);
  lba(pstart, 0);
  out(0xFD0A, 1);
  out(0xFD0F, 0x20);
  read_data(b, 512);
  CHECK(!memcmp(b + 54, "FAT16", 5) && b[11] == 0 && b[12] == 2, "FAT16 boot sector");
  CHECK(status() == 0x50, "read: done");

  /* write three sectors, read them back */
  u8 w[512 * 3];
  for (int i = 0; i < 512 * 3; i++) w[i] = (u8)(i * 7 + 3);
  lba(1000, 0);
  out(0xFD0A, 3);
  out(0xFD0F, 0x30);
  CHECK(status() == 0x58, "write: DRQ");
  write_data(w, 512 * 3);
  CHECK(status() == 0x50, "write: done (%02X)", status());
  CHECK(in(0xFD0B) == (u8)1002 && in(0xFD0C) == (u8)(1002 >> 8), "write: task file at the last sector");
  lba(1000, 0);
  out(0xFD0A, 3);
  out(0xFD0F, 0xC4); /* READ MULTIPLE */
  read_data(b, 512 * 3);
  CHECK(!memcmp(b, w, 512 * 3), "read back three sectors");
  CHECK(status() == 0x50, "read multiple: done");

  /* CHS: cylinder 0, head 15, sector 56 = LBA 15*63+55 = 1000 */
  out(0xFD0E, 0xA0 | 15);
  out(0xFD0B, 56);
  out(0xFD0C, 0);
  out(0xFD0D, 0);
  out(0xFD0A, 1);
  out(0xFD0F, 0x20);
  read_data(b, 512);
  CHECK(!memcmp(b, w, 512), "CHS read of LBA 1000");

  /* INITIALIZE DEVICE PARAMETERS: 4 heads, 32 sectors; LBA 1000 = C7 H3 S9 */
  out(0xFD0E, 0xA0 | 3);
  out(0xFD0A, 32);
  out(0xFD0F, 0x91);
  CHECK(status() == 0x50, "initialize device parameters");
  out(0xFD0B, 9);
  out(0xFD0C, 7);
  out(0xFD0D, 0);
  out(0xFD0E, 0xA0 | 3);
  out(0xFD0A, 1);
  out(0xFD0F, 0x20);
  read_data(b, 512);
  CHECK(!memcmp(b, w, 512), "CHS read with the new geometry");

  /* out of range */
  lba(n, 0);
  out(0xFD0A, 1);
  out(0xFD0F, 0x20);
  CHECK(status() == 0x51 && in(0xFD09) == 0x10, "read past the end: IDNF (%02X %02X)", status(), in(0xFD09));
  out(0xFD0F, 0x00);
  CHECK(status() == 0x51 && in(0xFD09) == 0x04, "unknown command: ABRT");

  /* software reset */
  out(0xFD06, 0x04);
  CHECK(in(0xFD06) & 0x80, "reset: busy");
  out(0xFD06, 0x00);
  CHECK(status() == 0x50 && in(0xFD0A) == 1 && in(0xFD0B) == 1 && in(0xFD09) == 1, "reset: signature");

  /* slave: absent, then present */
  out(0xFD0E, 0xB0);
  CHECK(status() == 0x00, "absent slave reads 0 while the master is present");
  out(0xFD0F, 0xEC);
  CHECK(status() == 0x00, "absent slave ignores commands");
  CHECK(CreateImage(path2, 16, err, 256) == 1, "create second image: %s", err);
  CHECK(SetImage(c, 1, path2, err, 256) == 16 * 2048, "slave inserted");
  lba(5, 1);
  out(0xFD0A, 1);
  out(0xFD0F, 0x30);
  write_data(w + 512, 512);
  lba(5, 0);
  out(0xFD0A, 1);
  out(0xFD0F, 0x20);
  read_data(b, 512);
  CHECK(memcmp(b, w + 512, 512) != 0, "master sector 5 untouched by the slave write");
  lba(5, 1);
  out(0xFD0A, 1);
  out(0xFD0F, 0x20);
  read_data(b, 512);
  CHECK(!memcmp(b, w + 512, 512), "slave sector 5 written");
  CHECK(SetImage(c, 1, "", err, 256) == 0, "eject slave");
  out(0xFD0E, 0xB0);
  CHECK(status() == 0x00, "ejected slave reads 0");

  /* the data is in the file */
  SetImage(c, 0, NULL, err, 256);
  FILE *f = fopen(path, "rb");
  CHECK(f != NULL, "image file");
  if (f) {
    fseek(f, 1000L * 512, SEEK_SET);
    size_t got = fread(b, 1, 512 * 3, f);
    CHECK(got == 512 * 3 && !memcmp(b, w, 512 * 3), "written sectors are in the image file");
    fclose(f);
  }
  CHECK(SetImage(c, 0, path, err, 256) == n, "reinsert master");

  /* --- RTC */
  time_t now = time(NULL);
  struct tm t = *localtime(&now);
  int s = bcd(rtc(0)), mi = bcd(rtc(2)), hr = bcd(rtc(4));
  int nowMin = t.tm_hour * 60 + t.tm_min, rtcMin = hr * 60 + mi;
  CHECK(abs(nowMin - rtcMin) <= 1 || abs(nowMin - rtcMin) >= 1439, "RTC time %02d:%02d:%02d vs %02d:%02d", hr, mi, s, t.tm_hour, t.tm_min);
  CHECK(bcd(rtc(7)) == t.tm_mday && bcd(rtc(8)) == t.tm_mon + 1 && bcd(rtc(9)) == t.tm_year % 100, "RTC date");
  CHECK(rtc(6) == t.tm_wday + 1, "RTC day of week");
  CHECK(rtc(13) == 0x80 && (rtc(10) & 0x80) == 0, "RTC valid, no update in progress");
  /* set 2030-06-15 12:34:56 */
  rtcw(11, 0x82);
  rtcw(0, 0x56); rtcw(2, 0x34); rtcw(4, 0x12); rtcw(7, 0x15); rtcw(8, 0x06); rtcw(9, 0x30);
  rtcw(11, 0x02);
  CHECK(GetRtcOffset(c) > 100000000.0 || now > 1900000000, "RTC offset after setting the time");
  CHECK(rtc(9) == 0x30 && rtc(8) == 0x06 && rtc(7) == 0x15 && rtc(4) == 0x12 && rtc(2) == 0x34, "RTC runs from the time set");
  /* binary and 12 hour modes */
  rtcw(11, 0x04);
  CHECK(rtc(9) == 30 && rtc(4) == (0x80 | 12), "RTC binary, 12 hour (%02X %02X)", rtc(9), rtc(4));
  rtcw(11, 0x02);
  /* RAM */
  rtcw(0x20, 0xA5);
  rtcw(0x7F, 0x3C);
  CHECK(rtc(0x20) == 0xA5 && rtc(0x7F) == 0x3C && RtcRam(c)[0x20] == 0xA5, "RTC RAM");

  /* --- mouse */
  CHECK(in(0xFD10) == 0x00, "mouse: no data");
  MouseMove(c, 10, 5); /* right 10, down 5 */
  CHECK(in(0xFD10) == (0x40 | 10), "mouse X");
  CHECK(in(0xFD10) == (0x80 | (-5 & 0x3F)), "mouse Y (up is positive)");
  CHECK(in(0xFD10) == 0xC0, "mouse buttons");
  CHECK(in(0xFD10) == 0x00, "mouse: end of packet");
  MouseButton(c, 1, 1);
  MouseButton(c, 2, 1);
  CHECK(in(0xFD10) == 0x40 && in(0xFD10) == 0x80 && in(0xFD10) == 0xC3 && in(0xFD10) == 0x00, "mouse buttons pressed");
  MouseButton(c, 1, 0);
  CHECK(in(0xFD10) == 0x40 && in(0xFD10) == 0x80 && in(0xFD10) == 0xC2 && in(0xFD10) == 0x00, "mouse button released");
  MouseButton(c, 2, 0);
  in(0xFD10); in(0xFD10); in(0xFD10); in(0xFD10);
  MouseWheel(c, -2);
  CHECK(in(0xFD10) == 0x40 && in(0xFD10) == 0x80 && in(0xFD10) == 0xC0 && in(0xFD10) == (0xE0 | (-2 & 0x1F)), "mouse wheel");
  CHECK(in(0xFD10) == 0x00, "mouse: end after wheel");
  MouseMove(c, 100, 0);
  int total = 0, packets = 0;
  for (int i = 0; i < 40; i++) {
    u8 v = in(0xFD10);
    if ((v & 0xC0) == 0x40) { int d = v & 0x3F; if (d & 0x20) d -= 64; total += d; packets++; }
  }
  CHECK(total == 100 && packets == 4, "long move split into packets (%d in %d)", total, packets);
  MouseEnable(c, 0);
  MouseMove(c, 5, 5);
  CHECK(in(0xFD10) == 0x00, "mouse off");

  /* --- RAM and ROM, on a fresh board in a 6128, then in a 464 */
  for (int model = 1; model >= 0; model--) {
    is6128 = model;
    static fakeZ80 zz[2];
    static fakeMachine mm[2];
    fakeMachine *k = &mm[model];
    fakeZ80 *q = &zz[model];
    *k = m; *q = z;
    k->z80 = q; q->tag = k; q->in = prevIn; q->outF = prevOut2;
    k->mapper = stockMapper; k->reset = prevReset; k->gate = 0x8C; k->pal = 0xC0; k->romSel = 0;
    for (int s = 0; s < 4; s++) { bW[s] = bR[s] = mem[s]; bD[s] = memD[s]; }
    o.pal = model ? OFF(pal) : -1;
    memset(basic, 0xBA, sizeof basic);
    void *d = Create();
    CHECK(Attach(d, k, &o) == 1, "attach %d", model);
    SetRam(d, 1);
#define O(p, v) q->outF(q, p, v)
#define I(p) q->in(q, p)
    po(0x4000, 0x11);
    for (int b = 0; b < 8; b++)
      for (int g = 0; g < 4; g++) { O(0x7F00, (u8)(0xC4 + b * 8 + g)); po(0x4000, (u8)(0x40 + b * 4 + g)); }
    int good = 1;
    for (int b = 0; b < 8; b++)
      for (int g = 0; g < 4; g++) { O(0x7F00, (u8)(0xC4 + b * 8 + g)); if (pk(0x4000) != 0x40 + b * 4 + g) good = 0; }
    CHECK(good, "RAM: 32 pages (model %d)", model);
    O(0x7F00, 0xC0);
    CHECK(pk(0x4000) == 0x11, "RAM: configuration 0");
    O(0x7F00, 0xC2 + 8);
    CHECK(pk(0x0000) == 0x44 && pk(0x4000) == 0x45 && pk(0xC000) == 0x47, "RAM: configuration 2");
    mem[3][1] = 0x33; mem[1][1] = 0x22;
    O(0x7F00, 0xC3);
    CHECK(pk(0x4001) == (model ? 0x33 : 0x22) && pk(0xC000) == 0x43, "RAM: configuration 3 (model %d)", model);
    O(0x7F00, 0xCD);
    u32 st = GetState(d);
    k->reset(k, 0);
    k->pal = 0xC0;
    k->mapper(k);
    CHECK(pk(0x4000) == 0x11, "RAM: reset selects configuration 0");
    SetState(d, st);
    CHECK(pk(0x4000) == 0x45, "RAM: state restored");
    O(0x7F00, 0xC0);
    SetRam(d, 0);
    O(0x7F00, 0xCC);
    CHECK(pk(0x4000) == (model ? mem[4][0] : 0x11), "RAM off: only the CPC's own");
    O(0x7F00, 0xC0);
    SetRam(d, 1);

    /* ROMs: blank ones are transparent */
    O(0x7F00, 0x84); /* upper ROM on */
    O(0xDF00, 5);
    CHECK(pk(0xC000) == 0xBA && RomUsed(d) == 0, "ROM: a blank slot shows BASIC");
    I(0xFD17);
    po(0x4000, 0x01); po(0x4001, 0x55); po(0x7FFF, 0x66);
    CHECK(pk(0x4001) == 0x55 && mem[1][0] == 0x11, "ROM: written at &4000, RAM untouched");
    O(0xDF00, 20);
    po(0x4000, 0x14);
    O(0x7F00, 0xC4);
    CHECK(pk(0x4000) == 0x14, "ROM: the window covers the RAM expansion");
    O(0x7F00, 0xC0);
    O(0xFD17, 0);
    CHECK(pk(0x4000) == 0x11 && k->mapper != NULL, "ROM: window closed");
    CHECK(RomUsed(d) == (1u << 5 | 1u << 20), "ROM: used slots %08X", RomUsed(d));
    CHECK(pk(0xC000) == 0x14, "ROM 20 at &C000");
    O(0xDF00, 5);
    CHECK(pk(0xC001) == 0x55 && pk(0xFFFF) == 0x66, "ROM 5 at &C000");
    po(0xC001, 0x99);
    CHECK(pk(0xC001) == 0x55 && mem[3][1] == 0x99, "ROM: writes at &C000 go to RAM");
    O(0x7F00, 0x8C);
    CHECK(pk(0xC001) == 0x99, "ROM: upper ROM off shows RAM");
    O(0x7F00, 0x84);
    O(0xDF00, 37);
    CHECK(pk(0xC001) == 0x55, "ROM: only 5 bits of the number count");
    O(0xDF00, 5);
    O(0xFD11, 0);
    CHECK(pk(0xC001) == 0xBA, "ROM: &FD11 out hides the ROMs");
    I(0xFD11);
    CHECK(pk(0xC001) == 0x55, "ROM: &FD11 in shows them");
    RomSlots(d, ~0u & ~(1u << 5), 0);
    CHECK(pk(0xC001) == 0xBA, "ROM: switch hides ROM 5");
    I(0xFD17);
    CHECK(pk(0x4001) == 0x55, "ROM: a hidden ROM still shows in the window");
    k->reset(k, 1);
    k->mapper(k);
    CHECK(pk(0x4000) == mem[1][0] && Rom(d)[5 * 0x4000 + 1] == 0x55, "ROM: reset closes the window, the battery keeps the ROM");
    RomSlots(d, ~0u, 1u << 5);
    CHECK(pk(0xC001) == 0xBA, "ROM: a reserved slot is left alone");
    RomSlots(d, ~0u, 0);
    /* another expansion on top of the board's mapper */
    topPrev = k->mapper;
    k->mapper = otherMapper;
    memset(other, 0x77, sizeof other);
    I(0xFD17);
    O(0xDF00, 5);
    CHECK(pk(0x4001) == 0x55, "ROM: the window wins over an expansion that hooked later");
    O(0xFD17, 0);
    CHECK(pk(0x4001) == 0x77 && k->mapper == otherMapper, "ROM: and gives it back");
    k->mapper = topPrev;
    k->mapper(k);
    /* ROM files: plain, and 32K with an AMSDOS header */
    static u8 file[128 + 0x8000];
    snprintf(path2, sizeof path2, "%s/sf2test.rom", dir);
    memset(file, 0, sizeof file);
    for (int i = 0; i < 0x8000; i++) file[128 + i] = (u8)(i / 0x4000 + (i & 15));
    f = fopen(path2, "wb");
    if (f) { fwrite(file + 128, 1, 0x4000, f); fclose(f); }
    CHECK(LoadRom(d, 9, path2, err, 256) == 1 && Rom(d)[9 * 0x4000 + 3] == 3, "ROM file");
    file[1] = 'A'; file[67] = 'A';
    f = fopen(path2, "wb");
    if (f) { fwrite(file, 1, sizeof file, f); fclose(f); }
    CHECK(LoadRom(d, 10, path2, err, 256) == 2 && Rom(d)[11 * 0x4000 + 3] == 4, "32K ROM file with a header");
    CHECK(LoadRom(d, 31, path2, err, 256) == 0, "ROM file that does not fit");
    ClearRom(d, 5);
    O(0xDF00, 5);
    CHECK(pk(0xC001) == 0xBA && !(RomUsed(d) >> 5 & 1), "ROM cleared");
    remove(path2);
  }

  SetImage(c, 0, NULL, err, 256);
  remove(path);
  remove(path2);
  printf("%d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
