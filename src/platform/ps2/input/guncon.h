/* GunCon 2 (USB) and GunCon 1 (controller port) support. */
#ifndef GUNCON_H
#define GUNCON_H
#include "guncon2_rpc.h"

#define GUNCON_PLAYERS 2

typedef struct {
    int present;   /* a gun is connected and reporting */
    int model;     /* 1 = GunCon 1 (trigger, A, B only), 2 = GunCon 2 */
    int x, y;      /* aim in the 256-wide canvas, y from the game's top line */
    int trigger;   /* shot being delivered to the game */
    int offscreen; /* that shot saw no light */
    unsigned buttons; /* GC2_* bits, active high (a GunCon 1 sets TRIGGER, A, B) */
} GunconAim;

void GunconResetState(void);            /* after an IOP reset */
/* Once per emulated frame. Player 1 is the GunCon 2 if connected, otherwise
 * the GunCon 1; with both connected the GunCon 1 is player 2 (swapped by
 * GunconSetGun1First).
 * logicalY: canvas line of the game's top line.
 * holdFrames: how long a shot's position is held (longest sensor check). */
void GunconUpdate(GunconAim aim[GUNCON_PLAYERS], int logicalY, int holdFrames);
void GunconDrawOverlay(int logicalY);   /* white flash / calibration target */
void GunconDrawDebug(void);             /* raw gun readings, if GUNCON_DEBUG */

/* Menu options, saved with GunconSaveOptions(). Flash: white screen on
 * every trigger to measure the aim (default off: the gun uses the game's
 * picture, and only shots it can't see get a check flash).
 * Gun1First: the GunCon 1 is player 1 when both guns are connected. */
int  GunconGetFlash(void);
void GunconSetFlash(int on);
int  GunconGetGun1First(void);
void GunconSetGun1First(int on);
void GunconSaveOptions(void);
#endif
