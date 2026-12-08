/*
 * sf2.c - SYMBiFACE II for Retro Virtual Machine 2.x (Amstrad CPC 464/664/6128)
 * Builds as sf2.dll on Windows (MSVC) and as sf2.so on Linux (gcc).
 *
 * The SYMBiFACE II is an expansion by Dr. Zed and Prodatron. This library emulates:
 *   IDE      &FD08-&FD0F  ATA task file (CS0); &FD06 alternate status / device control,
 *                         &FD07 drive address (CS1). Master and slave, each an image file
 *                         (raw .img, or .hdf with an RS-IDE header). The data register moves
 *                         16-bit words over the 8-bit bus: low byte first, then high byte.
 *   RTC      &FD15 (write) register select, &FD14 (read/write) data. A Dallas DS12885
 *                         (MC146818 compatible): time from this PC's clock plus an offset the CPC
 *                         sets by writing the time, and 114 bytes of battery-backed RAM.
 *   Mouse    &FD10 (read) PS/2 mouse, read until it returns 0:
 *                         01DDDDDD  X offset (signed, positive = right)
 *                         10DDDDDD  Y offset (signed, positive = up)
 *                         110BBBBB  buttons: bit 0 left, 1 right, 2 middle, 3 forward, 4 back
 *                         111WWWWW  wheel offset (signed)
 *                         00000000  no more data
 *   RAM      &7Fxx        512K, selected the dk'tronics way: OUT &7Fxx,&C0+8*b+c. On a 464/664,
 *                         configuration 3 does not move &C000 to &4000, as on the real board.
 *   ROM      512K of battery-backed RAM that the CPC sees as upper ROMs 0-31 (OUT &DFxx,n; only
 *                         the low 5 bits of n count). Switches hide ROMs 0-7 one by one, and
 *                         jumper J2 hides ROMs 8-31.
 *            &FD17        IN: the selected ROM also shows at &4000-&7FFF, to read and write,
 *                         whatever the switches say. OUT: ends that.
 *            &FD11        OUT: hides all the board's ROMs. IN: shows them again.
 *                         A blank slot (all one byte) does not hide another ROM of that number;
 *                         the real board has no such rule.
 *
 * RVM devices chain the emulator's C hooks: each device saves the previous handler and installs
 * its own. This library hooks z80->in and z80->outF (I/O), machine->reset and machine->mapper
 * (memory); ports that are not the SYMBiFACE II's go on to the previous handler.
 */
#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#define EXPORT __declspec(dllexport)
#else
#define _FILE_OFFSET_BITS 64
#define _POSIX_C_SOURCE 200809L
#include <unistd.h>
#include <sys/types.h>
#define EXPORT __attribute__((visibility("default")))
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t i64;

typedef u8 (*z80in)(void *z, u16 port);
typedef void (*z80out)(void *z, u16 port, u8 v);
typedef void (*mAction)(void *m);
typedef void (*mReset)(void *m, u32 hard);

/* Struct offsets, passed in from Lua (ffi.offsetof on RVM's own struct definitions) */
typedef struct {
  int z80, bankW, ram, bank, ramD, bankD, gate, romSel; /* machine struct */
  int pal;          /* CPC 6128 RAM configuration, -1 = none */
  int reset, mapper; /* rvmMachine (start of the machine struct) */
  int inF, outF, tag; /* z80 struct */
} sf2Offsets;

#define FIELD(T, base, off) (*(T *)((u8 *)(base) + (off)))

/* ------------------------------------------------------------------ files */
static FILE *open_utf8(const char *path, const char *mode) {
#ifdef _WIN32
  wchar_t wp[1024], wm[8];
  if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024)) return NULL;
  MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 8);
  return _wfopen(wp, wm);
#else
  return fopen(path, mode);
#endif
}

static int seek64(FILE *f, u64 pos) {
#ifdef _WIN32
  return _fseeki64(f, (__int64)pos, SEEK_SET);
#else
  return fseeko(f, (off_t)pos, SEEK_SET);
#endif
}

static i64 size64(FILE *f) {
#ifdef _WIN32
  if (_fseeki64(f, 0, SEEK_END)) return -1;
  return _ftelli64(f);
#else
  if (fseeko(f, 0, SEEK_END)) return -1;
  return (i64)ftello(f);
#endif
}

static int truncate64(FILE *f, u64 size) {
  fflush(f);
#ifdef _WIN32
  return _chsize_s(_fileno(f), (__int64)size) == 0;
#else
  return ftruncate(fileno(f), (off_t)size) == 0;
#endif
}

/* ------------------------------------------------------------------ IDE */
#define ST_BSY 0x80
#define ST_DRDY 0x40
#define ST_DSC 0x10
#define ST_DRQ 0x08
#define ST_ERR 0x01
#define ER_ABRT 0x04
#define ER_IDNF 0x10
#define MAX_LBA 0x0FFFFFFFu /* LBA28 */

typedef struct {
  FILE *f;
  int ro;
  u64 dataOff;      /* where sector 0 starts (an .hdf has a header) */
  u32 sectors;
  u16 cyls, heads, spt;    /* default geometry */
  u16 curHeads, curSpt;    /* set by INITIALIZE DEVICE PARAMETERS */
  u16 multiple;
} drive;

typedef struct {
  drive d[2];
  u8 feat, err, nsect, sect, lcyl, hcyl, select, status, devctl;
  u8 buf[512];
  u32 pos;
  u32 remaining;    /* sectors left in the command */
  u32 lba;
  int dir;          /* 0 none, 1 device -> CPC, 2 CPC -> device */
  int unit;         /* drive of the running command */
  int addr;         /* the running command transfers sectors (not IDENTIFY) */
  u32 reads, writes; /* sector counts (for tests) */
} ide;

static drive *cur(ide *c) { return &c->d[(c->select >> 4) & 1]; }

static void geometry(drive *d) {
  u32 n = d->sectors;
  d->heads = 16;
  d->spt = 63;
  u32 cyl = n / (16 * 63);
  if (cyl > 16383) cyl = 16383;
  if (cyl < 1) cyl = 1;
  d->cyls = (u16)cyl;
  d->curHeads = d->heads;
  d->curSpt = d->spt;
  d->multiple = 0;
}

static void signature(ide *c) {
  c->nsect = 1;
  c->sect = 1;
  c->lcyl = 0;
  c->hcyl = 0;
  c->select &= 0x10;
}

static void ide_reset(ide *c) {
  c->dir = 0;
  c->pos = 0;
  c->remaining = 0;
  c->err = 1; /* diagnostic: no error */
  c->status = ST_DRDY | ST_DSC;
  signature(c);
  for (int i = 0; i < 2; i++) {
    c->d[i].curHeads = c->d[i].heads;
    c->d[i].curSpt = c->d[i].spt;
  }
}

static void put_str(u16 *w, int words, const char *s) {
  /* ATA strings: two characters per word, the first in the high byte, padded with spaces */
  for (int i = 0; i < words; i++) {
    u8 a = *s ? (u8)*s++ : ' ';
    u8 b = *s ? (u8)*s++ : ' ';
    w[i] = (u16)(a << 8 | b);
  }
}

static void identify(ide *c, drive *d) {
  u16 w[256];
  memset(w, 0, sizeof w);
  w[0] = 0x0040; /* fixed device */
  w[1] = d->cyls;
  w[3] = d->heads;
  w[4] = (u16)(512 * d->spt);
  w[5] = 512;
  w[6] = d->spt;
  put_str(w + 10, 10, "RVMSF2000001");
  w[20] = 3;
  w[21] = 1;
  put_str(w + 23, 4, "1.0");
  put_str(w + 27, 20, "RVM SYMBiFACE II HDD");
  w[47] = 0x8010; /* READ/WRITE MULTIPLE: up to 16 sectors */
  w[49] = 0x0200; /* LBA */
  w[51] = 0x0200;
  w[53] = 0x0001; /* words 54-58 valid */
  u32 curCyl = (d->curHeads && d->curSpt) ? d->sectors / ((u32)d->curHeads * d->curSpt) : 0;
  if (curCyl > 65535) curCyl = 65535;
  u32 curCap = curCyl * d->curHeads * d->curSpt;
  w[54] = (u16)curCyl;
  w[55] = d->curHeads;
  w[56] = d->curSpt;
  w[57] = (u16)curCap;
  w[58] = (u16)(curCap >> 16);
  w[59] = d->multiple ? (u16)(0x100 | d->multiple) : 0;
  u32 lba = d->sectors > MAX_LBA ? MAX_LBA : d->sectors;
  w[60] = (u16)lba;
  w[61] = (u16)(lba >> 16);
  w[80] = 0x007E; /* ATA-1 .. ATA-6 */
  w[82] = 0x4000;
  w[83] = 0x4000;
  w[84] = 0x4000;
  w[85] = 0x4000;
  w[86] = 0x0000;
  w[87] = 0x4000;
  for (int i = 0; i < 256; i++) {
    c->buf[i * 2] = (u8)w[i];
    c->buf[i * 2 + 1] = (u8)(w[i] >> 8);
  }
}

/* The address in the task file: LBA, or CHS through the current geometry. ~0 = invalid */
static u32 get_lba(ide *c, drive *d) {
  if (c->select & 0x40) return (u32)(c->select & 0x0F) << 24 | (u32)c->hcyl << 16 | (u32)c->lcyl << 8 | c->sect;
  u32 cyl = (u32)c->hcyl << 8 | c->lcyl, head = c->select & 0x0F;
  if (!c->sect || c->sect > d->curSpt || head >= d->curHeads) return ~0u;
  return (cyl * d->curHeads + head) * d->curSpt + c->sect - 1;
}

static void set_lba(ide *c, drive *d, u32 lba) {
  if (c->select & 0x40) {
    c->sect = (u8)lba;
    c->lcyl = (u8)(lba >> 8);
    c->hcyl = (u8)(lba >> 16);
    c->select = (u8)((c->select & 0xF0) | ((lba >> 24) & 0x0F));
  } else if (d->curHeads && d->curSpt) {
    u32 s = lba % d->curSpt, t = lba / d->curSpt;
    u32 head = t % d->curHeads, cyl = t / d->curHeads;
    c->sect = (u8)(s + 1);
    c->lcyl = (u8)cyl;
    c->hcyl = (u8)(cyl >> 8);
    c->select = (u8)((c->select & 0xF0) | head);
  }
}

static void abort_cmd(ide *c, u8 err) {
  c->dir = 0;
  c->err = err;
  c->status = ST_DRDY | ST_DSC | ST_ERR;
}

static void done(ide *c) {
  c->dir = 0;
  c->status = ST_DRDY | ST_DSC;
}

static int read_sector(ide *c, drive *d, u32 lba) {
  if (!d->f || lba >= d->sectors) return 0;
  memset(c->buf, 0, 512);
  if (seek64(d->f, d->dataOff + (u64)lba * 512)) return 0;
  size_t n = fread(c->buf, 1, 512, d->f);
  (void)n; /* a short file reads as zeros */
  c->reads++;
  return 1;
}

static int write_sector(ide *c, drive *d, u32 lba) {
  if (!d->f || d->ro || lba >= d->sectors) return 0;
  if (seek64(d->f, d->dataOff + (u64)lba * 512)) return 0;
  if (fwrite(c->buf, 1, 512, d->f) != 512) return 0;
  fflush(d->f);
  c->writes++;
  return 1;
}

static void command(ide *c, u8 cmd) {
  drive *d = cur(c);
  if (!d->f) return; /* no drive answers */
  c->unit = (c->select >> 4) & 1;
  c->err = 0;
  c->addr = cmd != 0xEC;
  u32 count = c->nsect ? c->nsect : 256;
  switch (cmd) {
  case 0xEC: /* IDENTIFY DEVICE */
    identify(c, d);
    c->pos = 0;
    c->remaining = 1;
    c->dir = 1;
    c->status = ST_DRDY | ST_DSC | ST_DRQ;
    return;
  case 0x20: case 0x21: case 0xC4: { /* READ SECTORS (with/without retry), READ MULTIPLE */
    u32 lba = get_lba(c, d);
    if (lba == ~0u || lba >= d->sectors || lba + count > d->sectors) { abort_cmd(c, ER_IDNF); return; }
    c->lba = lba;
    c->remaining = count;
    if (!read_sector(c, d, lba)) { abort_cmd(c, ER_ABRT); return; }
    c->pos = 0;
    c->dir = 1;
    c->status = ST_DRDY | ST_DSC | ST_DRQ;
    return;
  }
  case 0x30: case 0x31: case 0xC5: { /* WRITE SECTORS, WRITE MULTIPLE */
    u32 lba = get_lba(c, d);
    if (d->ro) { abort_cmd(c, ER_ABRT); return; }
    if (lba == ~0u || lba >= d->sectors || lba + count > d->sectors) { abort_cmd(c, ER_IDNF); return; }
    c->lba = lba;
    c->remaining = count;
    c->pos = 0;
    c->dir = 2;
    c->status = ST_DRDY | ST_DSC | ST_DRQ;
    return;
  }
  case 0x40: case 0x41: { /* READ VERIFY SECTORS */
    u32 lba = get_lba(c, d);
    if (lba == ~0u || lba + count > d->sectors) { abort_cmd(c, ER_IDNF); return; }
    set_lba(c, d, lba + count - 1);
    done(c);
    return;
  }
  case 0x91: /* INITIALIZE DEVICE PARAMETERS */
    if (!c->nsect) { abort_cmd(c, ER_ABRT); return; }
    d->curHeads = (u16)((c->select & 0x0F) + 1);
    d->curSpt = c->nsect;
    done(c);
    return;
  case 0xC6: /* SET MULTIPLE MODE */
    if (c->nsect > 16 || (c->nsect & (c->nsect - 1))) { abort_cmd(c, ER_ABRT); return; }
    d->multiple = c->nsect;
    done(c);
    return;
  case 0x90: /* EXECUTE DEVICE DIAGNOSTIC */
    signature(c);
    done(c);
    c->err = 1;
    return;
  case 0xF8: /* READ NATIVE MAX ADDRESS */
    set_lba(c, d, (d->sectors > MAX_LBA ? MAX_LBA : d->sectors) - 1);
    done(c);
    return;
  case 0xE5: case 0x98: /* CHECK POWER MODE: active */
    c->nsect = 0xFF;
    done(c);
    return;
  case 0xEF: /* SET FEATURES (8-bit transfers, caches, ...): accepted */
  case 0xE7: case 0xEA: /* FLUSH CACHE */
  case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE6: /* power management */
  case 0x94: case 0x95: case 0x96: case 0x97: case 0x99:
  case 0x08: /* DEVICE RESET */
    done(c);
    return;
  default:
    if ((cmd & 0xF0) == 0x10 || (cmd & 0xF0) == 0x70) { done(c); return; } /* RECALIBRATE, SEEK */
    abort_cmd(c, ER_ABRT);
  }
}

static u8 data_read(ide *c) {
  if (c->dir != 1) return 0xFF;
  u8 v = c->buf[c->pos++];
  if (c->pos >= 512) {
    drive *d = &c->d[c->unit];
    c->pos = 0;
    if (--c->remaining == 0) {
      if (c->addr) { /* READ: the task file ends at the last sector read */
        set_lba(c, d, c->lba);
        c->nsect = 0;
      }
      done(c);
    } else {
      c->lba++;
      if (!read_sector(c, d, c->lba)) abort_cmd(c, ER_ABRT);
    }
  }
  return v;
}

static void data_write(ide *c, u8 v) {
  if (c->dir != 2) return;
  c->buf[c->pos++] = v;
  if (c->pos >= 512) {
    drive *d = &c->d[c->unit];
    c->pos = 0;
    if (!write_sector(c, d, c->lba)) { abort_cmd(c, ER_ABRT); return; }
    if (--c->remaining == 0) {
      set_lba(c, d, c->lba);
      c->nsect = 0;
      done(c);
    } else {
      c->lba++;
    }
  }
}

static u8 status_read(ide *c) {
  drive *d = cur(c);
  if (!d->f) return c->d[0].f || c->d[1].f ? 0x00 : 0xFF;
  return c->status;
}

static u8 ide_in(ide *c, u8 reg) {
  switch (reg) {
  case 0x08: return data_read(c);
  case 0x09: return cur(c)->f ? c->err : 0;
  case 0x0A: return c->nsect;
  case 0x0B: return c->sect;
  case 0x0C: return c->lcyl;
  case 0x0D: return c->hcyl;
  case 0x0E: return (u8)(c->select | 0xA0);
  case 0x0F: return status_read(c);
  case 0x06: return status_read(c); /* alternate status */
  default: return 0xFF;
  }
}

static void ide_out(ide *c, u8 reg, u8 v) {
  switch (reg) {
  case 0x08: data_write(c, v); break;
  case 0x09: c->feat = v; break;
  case 0x0A: c->nsect = v; break;
  case 0x0B: c->sect = v; break;
  case 0x0C: c->lcyl = v; break;
  case 0x0D: c->hcyl = v; break;
  case 0x0E: c->select = v; break;
  case 0x0F: command(c, v); break;
  case 0x06: /* device control: bit 2 = software reset */
    if ((c->devctl & 4) && !(v & 4)) ide_reset(c);
    else if (v & 4) { c->dir = 0; c->status = ST_BSY; }
    c->devctl = v;
    break;
  default: break;
  }
}

/* ------------------------------------------------------------------ RTC (DS12885) */
typedef struct {
  u8 reg[128];
  double offset;    /* seconds added to this PC's clock */
} rtc;

static u8 to_reg(rtc *r, int v) {
  return (r->reg[11] & 4) ? (u8)v : (u8)(((v / 10) << 4) | (v % 10)); /* binary or BCD */
}

static int from_reg(rtc *r, u8 v) {
  return (r->reg[11] & 4) ? v : ((v >> 4) & 0x0F) * 10 + (v & 0x0F);
}

/* Time registers from the clock */
static void rtc_refresh(rtc *r) {
  time_t now = time(NULL) + (time_t)r->offset;
  struct tm t;
#ifdef _WIN32
  localtime_s(&t, &now);
#else
  localtime_r(&now, &t);
#endif
  r->reg[0] = to_reg(r, t.tm_sec > 59 ? 59 : t.tm_sec);
  r->reg[2] = to_reg(r, t.tm_min);
  if (r->reg[11] & 2) {
    r->reg[4] = to_reg(r, t.tm_hour);
  } else {
    int h = t.tm_hour % 12;
    r->reg[4] = (u8)(to_reg(r, h ? h : 12) | (t.tm_hour >= 12 ? 0x80 : 0));
  }
  r->reg[6] = to_reg(r, t.tm_wday + 1);
  r->reg[7] = to_reg(r, t.tm_mday);
  r->reg[8] = to_reg(r, t.tm_mon + 1);
  r->reg[9] = to_reg(r, t.tm_year % 100);
}

/* The CPC set the time: keep the difference to this PC's clock */
static void rtc_settime(rtc *r) {
  struct tm t;
  memset(&t, 0, sizeof t);
  t.tm_sec = from_reg(r, r->reg[0]);
  t.tm_min = from_reg(r, r->reg[2]);
  if (r->reg[11] & 2) {
    t.tm_hour = from_reg(r, r->reg[4]);
  } else {
    int h = from_reg(r, r->reg[4] & 0x7F) % 12;
    t.tm_hour = h + ((r->reg[4] & 0x80) ? 12 : 0);
  }
  t.tm_mday = from_reg(r, r->reg[7]);
  t.tm_mon = from_reg(r, r->reg[8]) - 1;
  int y = from_reg(r, r->reg[9]);
  t.tm_year = (y < 80 ? 2000 + y : 1900 + y) - 1900;
  t.tm_isdst = -1;
  time_t set = mktime(&t);
  if (set != (time_t)-1) r->offset = (double)(set - time(NULL));
}

static u8 rtc_read(rtc *r, u8 a) {
  a &= 0x7F;
  int set = r->reg[11] & 0x80;
  if (a <= 9 && !set) rtc_refresh(r);
  switch (a) {
  case 10: return r->reg[10] & 0x7F; /* UIP always 0 */
  case 12: return 0;                 /* no interrupt flags */
  case 13: return 0x80;              /* valid RAM and time */
  default: return r->reg[a];
  }
}

static void rtc_write(rtc *r, u8 a, u8 v) {
  a &= 0x7F;
  int set = r->reg[11] & 0x80;
  if (a == 11) {
    if (!set && (v & 0x80)) rtc_refresh(r);          /* SET: freeze the time registers */
    int fmt = (r->reg[11] ^ v) & 6;
    if (fmt && !(v & 0x80)) { r->reg[11] = v; rtc_refresh(r); return; }
    r->reg[11] = v;
    if (set && !(v & 0x80)) rtc_settime(r);          /* time set: run from it */
    return;
  }
  if (a == 12 || a == 13) return;                    /* read only */
  if (a <= 9) {
    if (!set) rtc_refresh(r);
    r->reg[a] = v;
    if (!set && a != 1 && a != 3 && a != 5) rtc_settime(r);
    return;
  }
  r->reg[a] = v;
}

/* ------------------------------------------------------------------ PS/2 mouse */
typedef struct {
  int on;
  double ax, ay;      /* movement not yet sent */
  int wheel;
  u8 buttons, sent;   /* buttons now, and as last sent */
  int phase;          /* 0 idle, 1 X, 2 Y, 3 buttons, 4 wheel */
  int px, py;         /* the packet being sent */
} mouse;

static u8 mouse_read(mouse *m) {
  if (!m->on) return 0;
  for (;;) {
    switch (m->phase) {
    case 0: {
      int dx = (int)m->ax, dy = (int)m->ay;
      if (!dx && !dy && m->buttons == m->sent && !m->wheel) return 0;
      if (dx > 31) dx = 31;
      if (dx < -32) dx = -32;
      if (dy > 31) dy = 31;
      if (dy < -32) dy = -32;
      m->ax -= dx;
      m->ay -= dy;
      m->px = dx;
      m->py = dy;
      m->phase = 1;
      continue;
    }
    case 1:
      m->phase = 2;
      return (u8)(0x40 | (m->px & 0x3F));
    case 2:
      m->phase = 3;
      return (u8)(0x80 | (m->py & 0x3F));
    case 3:
      m->phase = 4;
      m->sent = m->buttons;
      return (u8)(0xC0 | (m->buttons & 0x1F));
    default: {
      m->phase = 0;
      int w = m->wheel;
      if (!w) return 0;
      if (w > 15) w = 15;
      if (w < -16) w = -16;
      m->wheel -= w;
      return (u8)(0xE0 | (w & 0x1F));
    }
    }
  }
}

/* ------------------------------------------------------------------ the board */
#define PAGE 0x4000
#define MEMSIZE (32 * PAGE) /* 512K: the RAM and the ROM */

typedef struct {
  u8 *ram, *rom;      /* 512K each */
  u8 *ramD, *romD;    /* debugger shadows, one byte per byte, as RVM's ramD */
  int ramOn;
  u8 cfg;             /* last RAM configuration byte (&C0..&FF) */
  u8 lastPal;         /* the 6128's own configuration when we last mapped */
  u32 visible;        /* ROM slots the switches and J2 show */
  u32 reserved;       /* ROM slots left to another device (the M4 Board) */
  u32 used;           /* ROM slots that are not blank */
  int romsOff;        /* OUT &FD11 */
  int window;         /* IN &FD17: the selected ROM is at &4000 */
  mAction topMapper;  /* what the window's mapper hook replaced */
  ide ide;
  rtc rtc;
  mouse mouse;
  u8 rtcAddr;
  void *machine, *z80;
  sf2Offsets o;
  z80in prevIn;
  z80out prevOut;
  mReset prevReset;
  mAction prevMapper;
} sf2;

#define MAX_INST 16
static struct { void *machine; sf2 *ctx; } g_inst[MAX_INST];
static int g_tagOff = 0xA8; /* z80->tag (the machine), set by sf2Attach */

static sf2 *lookup(void *machine) {
  for (int i = 0; i < MAX_INST; i++)
    if (g_inst[i].machine == machine) return g_inst[i].ctx;
  return NULL;
}

/* --- memory: the RAM expansion and the ROMs */
static int blank(const u8 *p) { return !memcmp(p, p + 1, PAGE - 1); }

static void scan_roms(sf2 *c) {
  c->used = 0;
  for (int i = 0; i < 32; i++)
    if (!blank(c->rom + i * PAGE)) c->used |= 1u << i;
}

static void map_ram(sf2 *c, void *m) {
  u8 **ram = FIELD(u8 **, m, c->o.ram), **ramD = FIELD(u8 **, m, c->o.ramD);
  u8 **bankW = FIELD(u8 **, m, c->o.bankW), **bankR = FIELD(u8 **, m, c->o.bank);
  u8 **bankD = FIELD(u8 **, m, c->o.bankD);
  int is6128 = c->o.pal >= 0;
  if (is6128) {
    /* a snapshot load (or anything else) changed the 6128's own configuration: follow it */
    u8 pal = FIELD(u8, m, c->o.pal) & 7;
    if (pal != c->lastPal) {
      c->lastPal = pal;
      c->cfg = (u8)((c->cfg & ~7) | pal);
    }
  }
  static const u8 layout[8][4] = { /* 0..3 = the CPC's 64K, 4..7 = the selected bank */
    {0, 1, 2, 3}, {0, 1, 2, 7}, {4, 5, 6, 7}, {0, 3, 2, 7},
    {0, 4, 2, 3}, {0, 5, 2, 3}, {0, 6, 2, 3}, {0, 7, 2, 3}};
  int cfg = c->cfg & 7, bank = (c->cfg >> 3) & 7;
  u8 gate = FIELD(u8, m, c->o.gate);
  for (int s = 0; s < 4; s++) {
    int k = layout[cfg][s];
    if (cfg == 3 && s == 1 && !is6128) k = 1; /* the 6128's own PAL moves &C000, not the board */
    u32 at = (u32)(bank * 4 + k - 4) * PAGE;
    u8 *p = k < 4 ? ram[k] : c->ram + at, *pd = k < 4 ? ramD[k] : c->ramD + at;
    bankW[s] = p;
    /* reads: the ROMs cover &0000 and &C000 while the gate array has them on */
    if ((s == 0 && !(gate & 4)) || (s == 3 && !(gate & 8))) continue;
    bankR[s] = p;
    bankD[s] = pd;
  }
}

static void map_window(sf2 *c, void *m) {
  u32 at = (u32)(FIELD(u8, m, c->o.romSel) & 31) * PAGE;
  FIELD(u8 **, m, c->o.bankW)[1] = FIELD(u8 **, m, c->o.bank)[1] = c->rom + at;
  FIELD(u8 **, m, c->o.bankD)[1] = c->romD + at;
}

static void map(sf2 *c, void *m) {
  if (c->ramOn) map_ram(c, m);
  u32 n = FIELD(u8, m, c->o.romSel) & 31;
  if (!c->romsOff && !(FIELD(u8, m, c->o.gate) & 8) && ((c->visible & c->used & ~c->reserved) >> n & 1)) {
    FIELD(u8 **, m, c->o.bank)[3] = c->rom + n * PAGE;
    FIELD(u8 **, m, c->o.bankD)[3] = c->romD + n * PAGE;
  }
  if (c->window) map_window(c, m);
}

static void sf2Mapper(void *m) {
  sf2 *c = lookup(m);
  if (!c) return;
  if (c->prevMapper) c->prevMapper(m);
  map(c, m);
}

/* While the ROM window is open this is the outermost mapper hook, so that a RAM expansion that
   hooked after this board does not map its RAM over the window */
static void sf2Top(void *m) {
  sf2 *c = lookup(m);
  if (!c) return;
  if (c->topMapper) c->topMapper(m);
  if (c->window) map_window(c, m);
}

/* Map memory again through the whole chain */
static void remap(sf2 *c) {
  if (!c->machine) return;
  mAction mp = FIELD(mAction, c->machine, c->o.mapper);
  if (mp) mp(c->machine); else map(c, c->machine);
}

static void set_window(sf2 *c, int on) {
  void *m = c->machine;
  if (!m || c->window == on) return;
  c->window = on;
  if (on) {
    c->topMapper = FIELD(mAction, m, c->o.mapper);
    FIELD(mAction, m, c->o.mapper) = sf2Top;
  } else {
    if (FIELD(mAction, m, c->o.mapper) == sf2Top) FIELD(mAction, m, c->o.mapper) = c->topMapper;
    /* a CPC 464's mapper may leave &4000 alone */
    FIELD(u8 **, m, c->o.bankW)[1] = FIELD(u8 **, m, c->o.bank)[1] = FIELD(u8 **, m, c->o.ram)[1];
    FIELD(u8 **, m, c->o.bankD)[1] = FIELD(u8 **, m, c->o.ramD)[1];
    scan_roms(c); /* the CPC may have written ROMs */
  }
  remap(c);
}

static void set_roms_off(sf2 *c, int off) {
  c->romsOff = off;
  remap(c);
}

/* The board decodes &FD00-&FD1F (A8-A15 = &FD, A5-A7 = 0) */
static int mine(u16 port) { return (port & 0xFFE0) == 0xFD00; }

static int board_in(sf2 *c, u8 r, u8 *v) {
  if (r <= 0x0F) { *v = ide_in(&c->ide, r); return 1; }
  if (r == 0x10) { *v = mouse_read(&c->mouse); return 1; }
  if (r == 0x14) { *v = rtc_read(&c->rtc, c->rtcAddr); return 1; }
  if (r == 0x11) { set_roms_off(c, 0); *v = 0xFF; return 1; }
  if (r == 0x17) { set_window(c, 1); *v = 0xFF; return 1; }
  return 0;
}

static int board_out(sf2 *c, u8 r, u8 v) {
  if (r <= 0x0F) { ide_out(&c->ide, r, v); return 1; }
  if (r == 0x14) { rtc_write(&c->rtc, c->rtcAddr, v); return 1; }
  if (r == 0x15) { c->rtcAddr = v; return 1; }
  if (r == 0x11) { set_roms_off(c, 1); return 1; }
  if (r == 0x17) { set_window(c, 0); return 1; }
  return 0;
}

static u8 sf2In(void *z, u16 port) {
  void *m = FIELD(void *, z, g_tagOff);
  sf2 *c = lookup(m);
  u8 v;
  if (c && mine(port) && board_in(c, (u8)port, &v)) return v;
  if (c && c->prevIn) return c->prevIn(z, port);
  return 0xFF;
}

static void sf2Out(void *z, u16 port, u8 v) {
  void *m = FIELD(void *, z, g_tagOff);
  sf2 *c = lookup(m);
  if (!c) return;
  if (mine(port) && board_out(c, (u8)port, v)) return;
  int ram = c->ramOn && !(port & 0x8000) && (v & 0xC0) == 0xC0;
  if (ram) c->cfg = v;
  if (c->prevOut) c->prevOut(z, port, v);
  if (ram) remap(c); /* a 464/664 ignores RAM configuration writes: map for it */
}

static void sf2Reset(void *m, u32 hard) {
  sf2 *c = lookup(m);
  if (!c) return;
  ide_reset(&c->ide);
  c->ide.select = 0;
  c->ide.devctl = 0;
  c->mouse.phase = 0;
  c->mouse.ax = c->mouse.ay = 0;
  c->mouse.wheel = 0;
  c->cfg = 0xC0;
  c->lastPal = 0;
  c->romsOff = 0;
  set_window(c, 0);
  if (hard) memset(c->ram, 0, MEMSIZE); /* the ROMs have a battery */
  if (c->prevReset) c->prevReset(m, hard);
  map(c, m);
}

/* ------------------------------------------------------------------ exports */
EXPORT void *sf2Create(void) {
  sf2 *c = (sf2 *)calloc(1, sizeof(sf2));
  if (!c) return NULL;
  c->ram = (u8 *)calloc(1, MEMSIZE);
  c->ramD = (u8 *)calloc(1, MEMSIZE);
  c->rom = (u8 *)malloc(MEMSIZE);
  c->romD = (u8 *)calloc(1, MEMSIZE);
  if (!c->ram || !c->ramD || !c->rom || !c->romD) {
    free(c->ram); free(c->ramD); free(c->rom); free(c->romD); free(c);
    return NULL;
  }
  memset(c->rom, 0xFF, MEMSIZE);
  c->visible = ~0u & ~(1u | 1u << 7); /* not over BASIC and AMSDOS */
  c->cfg = 0xC0;
  c->rtc.reg[10] = 0x26; /* oscillator on, 1024 Hz */
  c->rtc.reg[11] = 0x02; /* 24 hours, BCD */
  c->mouse.on = 1;
  ide_reset(&c->ide);
  return c;
}

EXPORT int sf2Attach(void *ctx, void *machine, const sf2Offsets *o) {
  sf2 *c = (sf2 *)ctx;
  if (!c || !machine) return 0;
  void *z = FIELD(void *, machine, o->z80);
  if (lookup(machine) == c && c->z80 == z) return 1; /* already in this machine's chains */
  /* RVM rebuilds the C machine whenever devices change: reuse this board's slot, or the slot
     of a machine that was re-created at the same address, before taking a free one */
  int i;
  for (i = 0; i < MAX_INST && g_inst[i].ctx != c; i++) ;
  if (i == MAX_INST)
    for (i = 0; i < MAX_INST && g_inst[i].machine != machine; i++) ;
  if (i == MAX_INST)
    for (i = 0; i < MAX_INST && g_inst[i].machine; i++) ;
  for (int j = 0; j < MAX_INST; j++)
    if (j != i && g_inst[j].machine == machine) g_inst[j].machine = NULL;
  if (i == MAX_INST) return 0;
  c->o = *o;
  g_tagOff = o->tag;
  c->machine = machine;
  c->z80 = z;
  c->window = 0;
  c->topMapper = NULL;
  c->lastPal = o->pal >= 0 ? (FIELD(u8, machine, o->pal) & 7) : 0;
  g_inst[i].machine = machine;
  g_inst[i].ctx = c;
  c->prevIn = FIELD(z80in, z, o->inF);
  FIELD(z80in, z, o->inF) = sf2In;
  c->prevOut = FIELD(z80out, z, o->outF);
  FIELD(z80out, z, o->outF) = sf2Out;
  c->prevReset = FIELD(mReset, machine, o->reset);
  FIELD(mReset, machine, o->reset) = sf2Reset;
  c->prevMapper = FIELD(mAction, machine, o->mapper);
  FIELD(mAction, machine, o->mapper) = sf2Mapper;
  map(c, machine);
  return 1;
}

/* Insert an image as drive unit (0 master, 1 slave); NULL or "" ejects it.
   Returns the number of sectors, or 0 on error (err gets the reason). */
EXPORT u32 sf2SetImage(void *ctx, int unit, const char *path, char *err, int errLen) {
  sf2 *c = (sf2 *)ctx;
  if (!c || unit < 0 || unit > 1) return 0;
  drive *d = &c->ide.d[unit];
  if (d->f) fclose(d->f);
  memset(d, 0, sizeof *d);
  if (!path || !*path) return 0;
  FILE *f = open_utf8(path, "r+b");
  int ro = 0;
  if (!f) { f = open_utf8(path, "rb"); ro = 1; }
  if (!f) { if (err) snprintf(err, (size_t)errLen, "cannot open %s", path); return 0; }
  u8 h[16];
  u64 off = 0;
  memset(h, 0, sizeof h);
  if (fread(h, 1, 16, f) == 16 && !memcmp(h, "RS-IDE\x1A", 7)) {
    if (h[8] & 1) {
      fclose(f);
      if (err) snprintf(err, (size_t)errLen, "%s stores half sectors (8-bit HDF); use a full-sector image", path);
      return 0;
    }
    off = (u64)(h[9] | h[10] << 8);
  }
  i64 size = size64(f);
  if (size < 0 || (u64)size < off + 512) {
    fclose(f);
    if (err) snprintf(err, (size_t)errLen, "%s is too small for a disk image", path);
    return 0;
  }
  u64 n = ((u64)size - off) / 512;
  if (n > MAX_LBA) n = MAX_LBA;
  d->f = f;
  d->ro = ro;
  d->dataOff = off;
  d->sectors = (u32)n;
  geometry(d);
  return d->sectors;
}

EXPORT int sf2ReadOnly(void *ctx, int unit) {
  sf2 *c = (sf2 *)ctx;
  return c && unit >= 0 && unit < 2 ? c->ide.d[unit].ro : 0;
}

/* --- a new image: MBR with one FAT16 partition that fills the disk, ready for SymbOS */
static void le16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void le32(u8 *p, u32 v) { le16(p, v); le16(p + 2, v >> 16); }

EXPORT int sf2CreateImage(const char *path, int sizeMB, char *err, int errLen) {
  if (sizeMB < 16 || sizeMB > 2000) { if (err) snprintf(err, (size_t)errLen, "size must be 16..2000 MB"); return 0; }
  u32 total = (u32)sizeMB * 2048;
  const u32 start = 63;                 /* partition start (track 1, as DOS tools do) */
  u32 psize = total - start;
  u32 spc = 1;                          /* FAT16 has at most 65524 clusters */
  while (psize / spc > 65000) spc *= 2;
  if (spc > 64) { if (err) snprintf(err, (size_t)errLen, "too large for FAT16"); return 0; }
  const u32 reserved = 1, rootEntries = 512, rootSecs = rootEntries * 32 / 512;
  u32 clusters = psize / spc, fatSecs;
  for (;;) {
    fatSecs = ((clusters + 2) * 2 + 511) / 512;
    u32 c2 = (psize - reserved - 2 * fatSecs - rootSecs) / spc;
    if (c2 >= clusters) break;
    clusters = c2;
  }
  FILE *f = open_utf8(path, "w+b");
  if (!f) { if (err) snprintf(err, (size_t)errLen, "cannot create %s", path); return 0; }
  int ok = truncate64(f, (u64)total * 512);
  u8 s[512];
  /* MBR */
  memset(s, 0, 512);
  u8 *pe = s + 446;
  pe[0] = 0x00;
  pe[1] = 1; pe[2] = 1; pe[3] = 0;      /* CHS start: head 1, sector 1, cylinder 0 */
  pe[4] = 0x06;                         /* FAT16 (>= 32MB) */
  pe[5] = 0xFE; pe[6] = 0xFF; pe[7] = 0xFF; /* CHS end: use LBA */
  le32(pe + 8, start);
  le32(pe + 12, psize);
  s[510] = 0x55; s[511] = 0xAA;
  ok = ok && !seek64(f, 0) && fwrite(s, 1, 512, f) == 512;
  /* boot sector */
  memset(s, 0, 512);
  s[0] = 0xEB; s[1] = 0x3C; s[2] = 0x90;
  memcpy(s + 3, "MSWIN4.1", 8);
  le16(s + 11, 512);
  s[13] = (u8)spc;
  le16(s + 14, reserved);
  s[16] = 2;
  le16(s + 17, rootEntries);
  le16(s + 19, psize < 65536 ? psize : 0);
  s[21] = 0xF8;
  le16(s + 22, fatSecs);
  le16(s + 24, 63);
  le16(s + 26, 16);
  le32(s + 28, start);
  le32(s + 32, psize < 65536 ? 0 : psize);
  s[36] = 0x80;
  s[38] = 0x29;
  le32(s + 39, (u32)time(NULL));
  memcpy(s + 43, "SYMBIFACE  ", 11);
  memcpy(s + 54, "FAT16   ", 8);
  s[510] = 0x55; s[511] = 0xAA;
  ok = ok && !seek64(f, (u64)start * 512) && fwrite(s, 1, 512, f) == 512;
  /* the two FATs: media byte and end-of-chain for clusters 0 and 1 */
  memset(s, 0, 512);
  s[0] = 0xF8; s[1] = 0xFF; s[2] = 0xFF; s[3] = 0xFF;
  for (int k = 0; k < 2; k++)
    ok = ok && !seek64(f, (u64)(start + reserved + k * fatSecs) * 512) && fwrite(s, 1, 512, f) == 512;
  /* the volume label in the root directory */
  memset(s, 0, 512);
  memcpy(s, "SYMBIFACE  ", 11);
  s[11] = 0x08;
  ok = ok && !seek64(f, (u64)(start + reserved + 2 * fatSecs) * 512) && fwrite(s, 1, 512, f) == 512;
  ok = fclose(f) == 0 && ok;
  if (!ok && err) snprintf(err, (size_t)errLen, "cannot write %s", path);
  return ok;
}

/* --- RAM */
EXPORT u8 *sf2Ram(void *ctx) { return ctx ? ((sf2 *)ctx)->ram : NULL; }

EXPORT void sf2SetRam(void *ctx, int on) {
  sf2 *c = (sf2 *)ctx;
  on = on != 0;
  if (!c || c->ramOn == on) return;
  c->cfg = 0xC0;
  if (c->machine) {
    if (on && c->o.pal >= 0) {
      c->lastPal = FIELD(u8, c->machine, c->o.pal) & 7;
      c->cfg |= c->lastPal;
    } else if (c->o.pal < 0) {
      map_ram(c, c->machine); /* back to the CPC's own 64K: a 464's mapper may not do it */
    }
  }
  c->ramOn = on;
  remap(c);
}

/* What the CPC set: RAM configuration | ROMs off << 8 | ROM window << 9 (for session states) */
EXPORT u32 sf2GetState(void *ctx) {
  sf2 *c = (sf2 *)ctx;
  return c ? (u32)c->cfg | (u32)c->romsOff << 8 | (u32)c->window << 9 : 0;
}

EXPORT void sf2SetState(void *ctx, u32 v) {
  sf2 *c = (sf2 *)ctx;
  if (!c) return;
  c->romsOff = v >> 8 & 1;
  if (c->ramOn) {
    c->cfg = (u8)(v | 0xC0);
    if (c->machine && c->o.pal >= 0) {
      /* keep the 6128's own configuration in step, so map_ram does not take it back */
      FIELD(u8, c->machine, c->o.pal) = (u8)((FIELD(u8, c->machine, c->o.pal) & ~7) | (c->cfg & 7));
      c->lastPal = c->cfg & 7;
    }
  }
  set_window(c, v >> 9 & 1);
  remap(c);
}

/* --- ROMs */
EXPORT u8 *sf2Rom(void *ctx) { return ctx ? ((sf2 *)ctx)->rom : NULL; }

/* The ROM contents changed from outside */
EXPORT void sf2RomChanged(void *ctx) {
  sf2 *c = (sf2 *)ctx;
  if (!c) return;
  scan_roms(c);
  remap(c);
}

EXPORT u32 sf2RomUsed(void *ctx) {
  sf2 *c = (sf2 *)ctx;
  if (!c) return 0;
  scan_roms(c);
  return c->used;
}

EXPORT void sf2RomSlots(void *ctx, u32 visible, u32 reserved) {
  sf2 *c = (sf2 *)ctx;
  if (!c) return;
  c->visible = visible;
  c->reserved = reserved;
  remap(c);
}

EXPORT void sf2ClearRom(void *ctx, int slot) {
  sf2 *c = (sf2 *)ctx;
  if (!c || slot < 0 || slot > 31) return;
  memset(c->rom + slot * PAGE, 0xFF, PAGE);
  sf2RomChanged(c);
}

/* Load a ROM file (with or without an AMSDOS header) into a slot; a file over 16K goes on into the
   next slots. Returns the number of slots, 0 on error. */
EXPORT int sf2LoadRom(void *ctx, int slot, const char *path, char *err, int errLen) {
  sf2 *c = (sf2 *)ctx;
  if (!c || slot < 0 || slot > 31) return 0;
  FILE *f = open_utf8(path, "rb");
  if (!f) { if (err) snprintf(err, (size_t)errLen, "cannot open %s", path); return 0; }
  i64 size = size64(f), skip = 0;
  u8 h[128];
  if (size > 128 && !seek64(f, 0) && fread(h, 1, 128, f) == 128) {
    u32 sum = 0;
    for (int i = 0; i < 67; i++) sum += h[i];
    if (sum && sum == (u32)(h[67] | h[68] << 8)) skip = 128;
  }
  size -= skip;
  int n = (int)((size + PAGE - 1) / PAGE);
  const char *bad = size <= 0 ? "is empty" : size > (i64)(32 - slot) * PAGE ? "does not fit in the ROM slots" : NULL;
  u8 *buf = bad ? NULL : (u8 *)malloc((size_t)n * PAGE);
  if (buf) {
    memset(buf, 0xFF, (size_t)n * PAGE);
    if (seek64(f, (u64)skip) || fread(buf, 1, (size_t)size, f) != (size_t)size) bad = "cannot be read";
    else memcpy(c->rom + slot * PAGE, buf, (size_t)n * PAGE);
    free(buf);
  } else if (!bad) {
    bad = "cannot be read";
  }
  fclose(f);
  if (bad) { if (err) snprintf(err, (size_t)errLen, "%s %s", path, bad); return 0; }
  sf2RomChanged(c);
  return n;
}

/* --- RTC */
EXPORT u8 *sf2RtcRam(void *ctx) { return ctx ? ((sf2 *)ctx)->rtc.reg : NULL; }
EXPORT double sf2GetRtcOffset(void *ctx) { return ctx ? ((sf2 *)ctx)->rtc.offset : 0; }
EXPORT void sf2SetRtcOffset(void *ctx, double s) { if (ctx) ((sf2 *)ctx)->rtc.offset = s; }

/* --- mouse: movement in pixels as RVM reports it (y down), buttons 1 left, 2 right, 3 middle */
EXPORT void sf2MouseEnable(void *ctx, int on) { if (ctx) ((sf2 *)ctx)->mouse.on = on != 0; }

EXPORT void sf2MouseMove(void *ctx, double dx, double dy) {
  sf2 *c = (sf2 *)ctx;
  if (!c) return;
  c->mouse.ax += dx;
  c->mouse.ay -= dy;
  /* do not let a long move pile up */
  if (c->mouse.ax > 256) c->mouse.ax = 256;
  if (c->mouse.ax < -256) c->mouse.ax = -256;
  if (c->mouse.ay > 256) c->mouse.ay = 256;
  if (c->mouse.ay < -256) c->mouse.ay = -256;
}

EXPORT void sf2MouseButton(void *ctx, int b, int down) {
  sf2 *c = (sf2 *)ctx;
  if (!c) return;
  static const u8 bits[6] = {0, 1, 2, 4, 16, 8}; /* 1 left, 2 right, 3 middle, 4 back, 5 forward */
  if (b < 1 || b > 5) return;
  if (down) c->mouse.buttons |= bits[b];
  else c->mouse.buttons &= (u8)~bits[b];
}

EXPORT void sf2MouseWheel(void *ctx, int d) {
  sf2 *c = (sf2 *)ctx;
  if (!c) return;
  c->mouse.wheel += d;
  if (c->mouse.wheel > 64) c->mouse.wheel = 64;
  if (c->mouse.wheel < -64) c->mouse.wheel = -64;
}

/* --- for tests: read and write the board's ports directly */
EXPORT u8 sf2PortIn(void *ctx, u16 port) {
  sf2 *c = (sf2 *)ctx;
  u8 v = 0xFF;
  if (c && mine(port)) board_in(c, (u8)port, &v);
  return v;
}

EXPORT void sf2PortOut(void *ctx, u16 port, u8 v) {
  sf2 *c = (sf2 *)ctx;
  if (c && mine(port)) board_out(c, (u8)port, v);
}

EXPORT u32 sf2Sectors(void *ctx, int unit) {
  sf2 *c = (sf2 *)ctx;
  return c && unit >= 0 && unit < 2 ? c->ide.d[unit].sectors : 0;
}
