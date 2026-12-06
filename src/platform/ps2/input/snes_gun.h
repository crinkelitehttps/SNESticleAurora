/* GunCons as Super Nintendo light guns. */
#ifndef SNES_GUN_H
#define SNES_GUN_H
class SnesSystem;
void SnesGunUpdate(SnesSystem *pSnes); /* once per frame, before it runs */
void SnesGunDrawOverlay(void);         /* after the game picture */
#endif
