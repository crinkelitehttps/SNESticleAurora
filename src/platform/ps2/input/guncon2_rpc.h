/* Shared between the IOP driver (guncon2.irx) and EE programs. */
#ifndef GUNCON2_RPC_H
#define GUNCON2_RPC_H
#include <tamtypes.h>

#define GUNCON2_RPC_ID 0x67633201
enum { GUNCON2_RPC_READ = 1, GUNCON2_RPC_SETMODE = 2 };

typedef struct {
    u32 connected;   /* 1 once the gun is configured and streaming */
    u32 seq;         /* number of reports received */
    u32 errors;      /* failed interrupt transfers */
    s32 last_result; /* last USB result code */
    u32 mode;        /* last mode byte sent to the gun */
    u32 len;         /* length of the last report */
    u8 raw[8];       /* last report as received */
    u32 pad[8];
} guncon2_state_t;   /* 64 bytes, one cache line */

/* Active-high button bits after decoding. */
#define GC2_LEFT    0x8000
#define GC2_DOWN    0x4000
#define GC2_RIGHT   0x2000
#define GC2_UP      0x1000
#define GC2_A       0x0800
#define GC2_B       0x0400
#define GC2_C       0x0200
#define GC2_START   0x0080
#define GC2_SELECT  0x0040
#define GC2_TRIGGER 0x0020
#endif
