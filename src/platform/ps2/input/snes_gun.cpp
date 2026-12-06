/* GunCons as Super Nintendo light guns. Port 2 gets a Super Scope or Konami Justifiers, chosen from the
 * cartridge title (snio.cpp). Player 1's gun is the Super Scope or the blue
 * Justifier, player 2's the pink Justifier. */
#include <string.h>
#include "types.h"
#include "snes.h"
#include "guncon.h"
#include "snes_gun.h"

enum { SNES_GUN_TOP = 8, HOLD_FRAMES = 8 }; /* picture starts 8 lines down */

static GunconAim s_Aim[GUNCON_PLAYERS];
static Bool s_Active;

/* Reload is a shot off the screen: GunCon 2 A or B, GunCon 1 B (its A is Start). */
static void _SnesGunReload(GunconAim *a)
{
    const unsigned reload = a->model == 1 ? GC2_B : (GC2_A | GC2_B);
    if (a->present && !a->trigger && (a->buttons & reload))
        a->trigger = a->offscreen = 1;
}

static void _SnesGunPos(const GunconAim *a, int i, SnesGunInputT *g)
{
    g->present[i] = a->present ? 1 : 0;
    g->offscreen[i] = (!a->present || a->offscreen) ? 1 : 0;
    g->x[i] = a->x;
    g->y[i] = a->y;
}

void SnesGunUpdate(SnesSystem *pSnes)
{
    const SnesGunTypeE eType = SnesGunGetType();
    SnesGunInputT g;

    s_Active = FALSE;
    if (eType == SNES_GUN_NONE)
    {
        pSnes->SetGunInput(SNES_GUN_NONE, NULL);
        return;
    }
    GunconUpdate(s_Aim, SNES_GUN_TOP, HOLD_FRAMES);
    if (!s_Aim[0].present)
    {
        pSnes->SetGunInput(SNES_GUN_NONE, NULL); /* no gun: the pad stays in port 2 */
        return;
    }
    s_Active = TRUE;

    memset(&g, 0, sizeof(g));
    if (eType == SNES_GUN_JUSTIFIER)
    {
        for (int i = 0; i < 2; i++)
        {
            GunconAim *a = &s_Aim[i];
            _SnesGunReload(a);
            _SnesGunPos(a, i, &g);
            g.trigger[i] = a->trigger ? 1 : 0;
            g.start[i] = (a->buttons & (a->model == 1 ? GC2_A : GC2_START)) ? 1 : 0;
        }
    }
    else
    {
        /* Super Scope: trigger = fire. GunCon 2: A cursor, B turbo, Start
           pause. GunCon 1: B cursor, A pause (no turbo). */
        const GunconAim *a = &s_Aim[0];
        _SnesGunPos(a, 0, &g);
        g.trigger[0] = a->trigger ? 1 : 0;
        if (a->model == 1)
        {
            g.cursor = (a->buttons & GC2_B) ? 1 : 0;
            g.start[0] = (a->buttons & GC2_A) ? 1 : 0;
        }
        else
        {
            g.cursor = (a->buttons & GC2_A) ? 1 : 0;
            g.turbo = (a->buttons & GC2_B) ? 1 : 0;
            g.start[0] = (a->buttons & GC2_START) ? 1 : 0;
        }
    }
    pSnes->SetGunInput(eType, &g);
}

void SnesGunDrawOverlay(void)
{
    if (s_Active)
        GunconDrawOverlay(SNES_GUN_TOP);
    if (SnesGunGetType() != SNES_GUN_NONE)
        GunconDrawDebug();
}
