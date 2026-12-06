/* GunCon 2 (USB) and GunCon 1 (controller port) support.
 *
 * A gun only knows where it points while it sees light. By default a shot
 * fires at once at the last lit position and keeps tracking while held. With
 * the "Gun flash" option on, a trigger pull first whites out the picture for
 * a few frames, samples the position, and only then passes the shot to the
 * game with that position held still, so dark scenes never disturb the aim.
 *
 * Each gun has its own aim, shot state and calibration (saved separately).
 * Only one gun calibrates at a time; the other waits its turn. */
#include <kernel.h>
#include <sifrpc.h>
#include <libpad.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "types.h"
#include "guncon.h"
#include "input.h"
#include "font.h"

extern "C" {
#include "gs.h"
#include "gpprim.h"
#include "gskit_backend.h"
int GunconDriverAvailable(void);
}

enum { FLASH_SETTLE = 3, FLASH_MAX = 7, TRIGGER_FRAMES = 3, MARK_FRAMES = 60 };
/* Flash off: a shot fires at once only if the gun saw the picture this
 * recently; otherwise one check flash tells pointing away from a dark spot. */
enum { RECENT_LIGHT = 2 };
enum { ST_IDLE, ST_FLASH, ST_FIRE };
enum { GUN2, GUN1, NGUNS }; /* GunCon 2 first: it is player 1 when both are in */
#define GUNCON_SHOT_MARKS 0 /* 1 = draw the last shot for debugging */
#define GUNCON_DEBUG 0      /* 1 = raw readings on screen in gun games */

#define CAL_X1 51
#define CAL_Y1 48
#define CAL_X2 204
#define CAL_Y2 192

struct CalFile { u32 magic; float x0, xs, y0, ys; };

/* What differs between the two models. */
struct GunKind {
    const char *name, *calKey;   /* calKey: how to start/skip calibration */
    const char *cfg[2];
    u32 magic;
    float defX, defXRange, defY, defYRange; /* raw values at the picture's edges */
    int minDX, minDY;            /* smallest raw spread between the two targets */
};

static const GunKind s_Kind[NGUNS] = {
    {"GUNCON 2", "C", {"mc0:/SNESticle/guncon.cfg", "mc1:/SNESticle/guncon.cfg"},
     0x32434e47 /* "GNC2" */, 175.0f, 545.0f, 20.0f, 220.0f, 40, 10},
    /* psx-spx: X about 77..461, Y about 25..248 on a 60Hz picture. */
    {"GUNCON 1", "A+B", {"mc0:/SNESticle/guncon1.cfg", "mc1:/SNESticle/guncon1.cfg"},
     0x31434e47 /* "GNC1" */, 77.0f, 384.0f, 25.0f, 224.0f, 25, 10},
};

struct Gun {
    int present;
    int rawX, rawY;
    unsigned btn, prev;           /* GC2_* bits, active high */
    int state, frame, x, y, off;
    int dark;                     /* frames since the gun last saw light */
    int calStep, calX, calY;      /* step 1,2 = targets, 3 = aim test */
    int calReady, calPending;     /* loaded/done/skipped; wants a turn */
    /* Calibration maps raw numbers to a physical place on the TV (video
     * clocks, scanlines), so it holds for every console, overscan and offset. */
    float x0, xs, y0, ys;
    int mark, markX, markY, markRawX, markRawY;
};

static Gun s_Gun[NGUNS];
static int s_CalGun = -1;         /* gun showing the calibration screen */
static int s_LogicalY;
static int s_DebugUpdates;           /* GunconUpdate calls, for GunconDrawDebug */

/* Options (menu): white flash on trigger, and which gun is player 1. */
struct OptFile { u32 magic, flash, gun1First; };
static const char *const s_OptCfg[2] = {"mc0:/SNESticle/gunopts.cfg",
                                        "mc1:/SNESticle/gunopts.cfg"};
enum { OPT_MAGIC = 0x504f4e47 /* "GNOP" */ };
static int s_OptLoaded, s_Flash, s_Gun1First;

static void LoadOptions(void)
{
    if (s_OptLoaded)
        return;
    s_OptLoaded = 1;
    for (int i = 0; i < 2; i++)
    {
        OptFile o;
        FILE *f = fopen(s_OptCfg[i], "rb");
        if (!f)
            continue;
        const int ok = fread(&o, 1, sizeof(o), f) == sizeof(o);
        fclose(f);
        if (ok && o.magic == OPT_MAGIC)
        {
            s_Flash = o.flash ? 1 : 0;
            s_Gun1First = o.gun1First ? 1 : 0;
            return;
        }
    }
}

void GunconSaveOptions(void)
{
    LoadOptions();
    const OptFile o = {OPT_MAGIC, (u32)s_Flash, (u32)s_Gun1First};
    for (int i = 0; i < 2; i++)
    {
        FILE *f = fopen(s_OptCfg[i], "wb");
        if (!f)
            continue;
        const int ok = fwrite(&o, 1, sizeof(o), f) == sizeof(o);
        if (fclose(f) == 0 && ok)
            return;
    }
}

int  GunconGetFlash(void)         { LoadOptions(); return s_Flash; }
void GunconSetFlash(int on)       { LoadOptions(); s_Flash = on ? 1 : 0; }
int  GunconGetGun1First(void)     { LoadOptions(); return s_Gun1First; }
void GunconSetGun1First(int on)   { LoadOptions(); s_Gun1First = on ? 1 : 0; }

/* GunCon 2 transport */
static SifRpcClientData_t s_Client __attribute__((aligned(64)));
static u8 s_Buf[64] __attribute__((aligned(64)));
static int s_Bound;               /* 0 = not tried, 1 = ready, -1 = unavailable */
static int s_SentMode = -1;
static guncon2_state_t s_Gc2;

/* Canvas (256x240) position to TV position. The calibration crosses sit at
 * fixed canvas positions, whatever the game's picture height. */
static void ToTv(float cx, float cy, float *tx, float *ty)
{
    float x, w, y, h;
    GSK_GetScanout(&x, &w, &y, &h);
    *tx = x + cx * w / 256.0f;
    *ty = y + cy * h / 240.0f;
}

/* Rough guess, used only if calibration is skipped. */
static void DefaultCal(Gun *g, const GunKind *k)
{
    float x, w, y, h;
    GSK_GetScanout(&x, &w, &y, &h);
    g->xs = 2560.0f / k->defXRange;
    g->ys = 240.0f / k->defYRange;
    g->x0 = x - k->defX * g->xs;
    g->y0 = y - k->defY * g->ys;
}

void GunconResetState(void)
{
    s_Bound = 0;
    s_SentMode = -1;
    memset(&s_Gc2, 0, sizeof(s_Gc2));
}

static int LoadCal(Gun *g, const GunKind *k)
{
    for (int i = 0; i < 2; i++)
    {
        CalFile c;
        FILE *f = fopen(k->cfg[i], "rb");
        if (!f)
            continue;
        const int ok = fread(&c, 1, sizeof(c), f) == sizeof(c);
        fclose(f);
        if (ok && c.magic == k->magic && c.xs > 0.5f && c.xs < 50.0f &&
            c.ys > 0.05f && c.ys < 10.0f)
        {
            g->x0 = c.x0; g->xs = c.xs; g->y0 = c.y0; g->ys = c.ys;
            return 1;
        }
    }
    return 0;
}

static void SaveCal(const Gun *g, const GunKind *k)
{
    const CalFile c = {k->magic, g->x0, g->xs, g->y0, g->ys};
    for (int i = 0; i < 2; i++)
    {
        FILE *f = fopen(k->cfg[i], "wb");
        if (!f)
            continue;
        const int ok = fwrite(&c, 1, sizeof(c), f) == sizeof(c);
        if (fclose(f) == 0 && ok)
            return;
    }
}

static int Call(int fno)
{
    if (SifCallRpc(&s_Client, fno, 0, s_Buf, 64, s_Buf, 64, NULL, NULL) < 0)
        return -1;
    memcpy(&s_Gc2, s_Buf, sizeof(s_Gc2));
    return 0;
}

static int Ready(void)
{
    if (s_Bound == 0)
    {
        s_Bound = -1;
        if (GunconDriverAvailable())
        {
            for (int i = 0; i < 50; i++)
            {
                if (SifBindRpc(&s_Client, GUNCON2_RPC_ID, 0) >= 0 && s_Client.server)
                {
                    s_Bound = 1;
                    break;
                }
                usleep(2000);
            }
        }
    }
    return s_Bound == 1;
}

static void ReadGunCon2(Gun *g)
{
    g->present = Ready() && Call(GUNCON2_RPC_READ) >= 0 && s_Gc2.connected && s_Gc2.seq;
    if (!g->present)
    {
        s_SentMode = -1;
        return;
    }
    const int progressive = (g_GskVideoMode == GSK_VIDMODE_240P) ? 1 : 0;
    if (progressive != s_SentMode)
    {
        *(u32 *)s_Buf = progressive;
        Call(GUNCON2_RPC_SETMODE);
        s_SentMode = progressive;
    }
    g->btn = (((s_Gc2.raw[0] << 8) | s_Gc2.raw[1]) ^ 0xffff) & 0xfee0;
    g->rawX = s_Gc2.raw[2] | (s_Gc2.raw[3] << 8);
    g->rawY = s_Gc2.raw[4] | (s_Gc2.raw[5] << 8);
}

/* The GunCon 1 has only trigger, A and B; A+B together stands in for C. */
static void ReadGunCon1(Gun *g)
{
    Uint32 b, x, y;
    g->present = InputGetNamcoGun(&b, &x, &y);
    if (!g->present)
        return;
    g->rawX = (int)x;
    g->rawY = (int)y;
    g->btn = ((b & PAD_CIRCLE) ? GC2_TRIGGER : 0) |
             ((b & PAD_START) ? GC2_A : 0) | ((b & PAD_CROSS) ? GC2_B : 0);
    if ((g->btn & (GC2_A | GC2_B)) == (GC2_A | GC2_B))
        g->btn = (g->btn & ~(GC2_A | GC2_B)) | GC2_C;
}

static int SeesLight(const Gun *g, int kind)
{
    if (kind == GUN2)
        return g->rawX > 20 && g->rawY > 2;
    /* GunCon 1 reports X=1, Y=10 when it saw nothing. */
    return g->rawX > 1 && g->rawY > 0;
}

static void Aim(Gun *g)
{
    float x, w, y, h;
    GSK_GetScanout(&x, &w, &y, &h);
    g->x = (int)((g->x0 + g->rawX * g->xs - x) * 256.0f / w);
    g->y = (int)((g->y0 + g->rawY * g->ys - y) * 240.0f / h) - s_LogicalY;
    if (g->x < 0) g->x = 0;
    if (g->x > 255) g->x = 255;
    if (g->y < 0) g->y = 0;
    if (g->y > 239) g->y = 239;
}

static void CalibrationShot(Gun *g, int kind)
{
    const GunKind *k = &s_Kind[kind];
    if (!SeesLight(g, kind))
        return;
    if (g->calStep == 3)
    {
        SaveCal(g, k);
        g->calStep = 0;
        return;
    }
    if (g->calStep == 1)
    {
        g->calX = g->rawX;
        g->calY = g->rawY;
        g->calStep = 2;
        return;
    }
    if (g->rawX - g->calX > k->minDX && g->rawY - g->calY > k->minDY)
    {
        float x1, y1, x2, y2;
        ToTv(CAL_X1, CAL_Y1, &x1, &y1);
        ToTv(CAL_X2, CAL_Y2, &x2, &y2);
        g->xs = (x2 - x1) / (g->rawX - g->calX);
        g->ys = (y2 - y1) / (g->rawY - g->calY);
        g->x0 = x1 - g->calX * g->xs;
        g->y0 = y1 - g->calY * g->ys;
        g->calStep = 3;
        return;
    }
    g->calStep = 1; /* shots too close together or reversed: start again */
}

static void UpdateGun(int kind, GunconAim *pAim, int holdFrames)
{
    Gun *g = &s_Gun[kind];

    if (kind == GUN2)
        ReadGunCon2(g);
    else
        ReadGunCon1(g);

    memset(pAim, 0, sizeof(*pAim));
    if (!g->present)
    {
        g->state = ST_IDLE;
        g->calStep = g->calPending = 0;
        g->prev = 0;
        if (s_CalGun == kind)
            s_CalGun = -1;
        return;
    }

    const unsigned hit = g->btn & ~g->prev;
    g->prev = g->btn;
    pAim->present = 1;
    pAim->model = kind == GUN1 ? 1 : 2;
    pAim->buttons = g->btn;

    if (!g->calReady)
    {
        g->calReady = 1;
        if (!LoadCal(g, &s_Kind[kind]))
        {
            DefaultCal(g, &s_Kind[kind]);
            g->calPending = 1;
        }
    }

    if (hit & GC2_C)
    {
        /* C starts, C during the aim test redoes, C on a target cancels. */
        if (s_CalGun == kind)
            g->calStep = (g->calStep == 3) ? 1 : 0;
        else if (s_CalGun < 0)
            g->calPending = 1;
        g->state = ST_IDLE;
    }
    if (g->calPending && s_CalGun < 0)
    {
        g->calPending = 0;
        g->calStep = 1;
        s_CalGun = kind;
    }
    if (s_CalGun == kind && !g->calStep)
        s_CalGun = -1;

    if (s_CalGun >= 0)
    {
        /* Someone is calibrating: hold this gun's shots until it is done. */
        if (s_CalGun == kind)
        {
            if (hit & GC2_TRIGGER)
                CalibrationShot(g, kind);
            else if (g->calStep == 3 && SeesLight(g, kind))
                Aim(g);
            if (!g->calStep)
                s_CalGun = -1;
        }
        g->state = ST_IDLE;
        pAim->buttons = 0;
        pAim->x = g->x;
        pAim->y = g->y;
        return;
    }

    const int light = SeesLight(g, kind);
    g->dark = light ? 0 : g->dark + 1;

    switch (g->state)
    {
    case ST_IDLE:
        if (light)
            Aim(g);
        if ((hit & GC2_TRIGGER) && (s_Flash || g->dark > RECENT_LIGHT))
        {
            /* Flash on, or the gun can't see the picture (pointing away, or
               at a dark spot): flash white to find out. */
            g->state = ST_FLASH;
            g->frame = 0;
        }
        else if (hit & GC2_TRIGGER)
        {
            /* Flash off and the gun sees the picture: shoot there now. */
            g->off = 0;
            g->state = ST_FIRE;
            g->frame = 0;
        }
        break;

    case ST_FIRE:
        /* No flash: keep following the gun while the shot is held, so a
           game that lights up its own targets gets the exact spot. */
        if (!s_Flash && light)
        {
            Aim(g);
            g->off = 0;
        }
        break;

    case ST_FLASH:
        g->frame++;
        if (g->frame >= FLASH_SETTLE && SeesLight(g, kind))
        {
            Aim(g);
            g->off = 0;
            g->state = ST_FIRE;
            g->frame = 0;
        }
        else if (g->frame >= FLASH_MAX)
        {
            g->off = 1;
            g->state = ST_FIRE;
            g->frame = 0;
        }
        break;
    }

    if (g->mark)
        g->mark--;
    if (g->state == ST_FIRE)
    {
        if (g->frame == 0)
        {
            g->mark = MARK_FRAMES;
            g->markX = g->x;
            g->markY = g->y;
            g->markRawX = g->rawX;
            g->markRawY = g->rawY;
        }
        pAim->trigger = g->frame < TRIGGER_FRAMES;
        pAim->offscreen = g->off;
        if (++g->frame >= holdFrames)
            g->state = ST_IDLE;
    }
    pAim->x = g->x;
    pAim->y = g->y;
}

void GunconUpdate(GunconAim aim[GUNCON_PLAYERS], int logicalY, int holdFrames)
{
    GunconAim a[NGUNS];
    int n = 0;

    s_LogicalY = logicalY;
    s_DebugUpdates++;
    for (int i = 0; i < NGUNS; i++)
        UpdateGun(i, &a[i], holdFrames);

    memset(aim, 0, sizeof(GunconAim) * GUNCON_PLAYERS);
    LoadOptions();
    for (int j = 0; j < NGUNS && n < GUNCON_PLAYERS; j++)
    {
        const int i = s_Gun1First ? NGUNS - 1 - j : j;
        if (a[i].present)
            aim[n++] = a[i];
    }
}

static void Rect(int x0, int y0, int x1, int y1, Uint32 c)
{
    GPPrimRect((Uint32)x0 << 4, (Uint32)y0 << 4, c,
               (Uint32)x1 << 4, (Uint32)y1 << 4, c, 9u << 4, 0);
}

static void Cross(int x, int y, Uint32 c)
{
    Rect(x - 8, y, x + 9, y + 1, c);
    Rect(x, y - 8, x + 1, y + 9, c);
}

void GunconDrawOverlay(int logicalY)
{
    const Uint32 red = 0x800000FFu;

    if (s_CalGun >= 0)
    {
        const Gun *g = &s_Gun[s_CalGun];
        const GunKind *k = &s_Kind[s_CalGun];
        Rect(0, 0, 256, 256, 0x80FFFFFFu);
        FontSelect(2);
        FontColor4f(0.0f, 0.0f, 0.0f, 1.0f);
        if (g->calStep == 3)
        {
            Cross(g->x, g->y + logicalY, red);
            FontPrintf(48, 100, "%s AIM TEST", k->name);
            FontPuts(48, 116, "Trigger: accept and save");
            FontPrintf(48, 132, "%s: calibrate again", k->calKey);
        }
        else
        {
            Cross(g->calStep == 1 ? CAL_X1 : CAL_X2,
                  g->calStep == 1 ? CAL_Y1 : CAL_Y2, red);
            FontPrintf(48, 100, "%s CALIBRATION", k->name);
            FontPrintf(48, 116, "Shoot the red cross (%d of 2)", g->calStep);
            FontPrintf(48, 132, "%s: skip", k->calKey);
        }
        return;
    }

    for (int i = 0; i < NGUNS; i++)
        if (s_Gun[i].present && s_Gun[i].state == ST_FLASH)
        {
            Rect(0, 0, 256, 256, 0x80FFFFFFu);
            return;
        }

    /* Debug: show where the last shot landed and what the gun said. */
    if (GUNCON_SHOT_MARKS)
        for (int i = 0; i < NGUNS; i++)
        {
            const Gun *g = &s_Gun[i];
            if (!g->mark)
                continue;
            Cross(g->markX, g->markY + logicalY, red);
            FontSelect(2);
            FontColor4f(1.0f, 1.0f, 1.0f, 1.0f);
            FontPrintf(24, 24 + 16 * i, "%s %s raw %d,%d at %d,%d", s_Kind[i].name,
                       g->off ? "NO LIGHT" : "shot", g->markRawX, g->markRawY,
                       g->markX, g->markY);
        }
}

void GunconDrawDebug(void)
{
    if (!GUNCON_DEBUG)
        return;
    FontSelect(2);
    FontColor4f(1.0f, 0.0f, 1.0f, 1.0f); /* magenta: readable on white and black */
    for (int p = 0; p < 2; p++)
    {
        int st = 0, rd = 0;
        Uint8 r[8] = {0};
        Uint32 polls = 0;
        InputGetPortDebug(p, &st, &rd, r, &polls);
        FontPrintf(8, 16 + 10 * p, "P%d st%d rd%d %02x %02x %02x %02x %02x %02x %02x %02x",
                   p + 1, st, rd, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
        if (p == 1)
            FontPrintf(8, 36, "polls %u upd %d", (unsigned)polls, s_DebugUpdates);
    }
    for (int i = 0; i < NGUNS; i++)
    {
        const Gun *g = &s_Gun[i];
        FontPrintf(8, 46 + 10 * i, "%s pr%d x%d y%d b%04x st%d cal%d/%d",
                   i == GUN2 ? "GC2" : "GC1", g->present, g->rawX, g->rawY,
                   g->btn, g->state, g->calStep, s_CalGun);
    }
}
