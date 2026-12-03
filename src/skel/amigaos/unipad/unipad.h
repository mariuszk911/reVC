/* SPDX-License-Identifier: MPL-2.0
 * Copyright (c) 2026 Leigh "Lemaru" Russ
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * unipad/unipad.h - full state of Xbox One / Series pads, as published by
 * unipad.class (Poseidon) / unipad.usbclass (Neptune).
 *
 * lowlevel.library can only carry a CD32 pad. The class also publishes every
 * control of up to four pads in a public SignalSemaphore. Read it like this:
 *
 *   struct UniPads *st;
 *   Forbid();
 *   if ((st = (struct UniPads *)FindSemaphore(UNIPADSTATE_NAME))) {
 *       ObtainSemaphoreShared(&st->us_Sem);
 *       Permit();
 *       ... copy what you need from st->us_Pad[] ...
 *       ReleaseSemaphore(&st->us_Sem);
 *   } else Permit();
 *
 * Do not keep the pointer between reads: the semaphore disappears when the
 * class is expunged. The structure only ever grows at its end: fields
 * marked "version n" below exist when us_Version >= n, everything before
 * them is always there.
 *
 * Rumble (version 3): call us_SetMotors while holding the semaphore (shared
 * is enough), so the class cannot go away during the call:
 *
 *   if (st->us_Version >= 3 && st->us_SetMotors)
 *       st->us_SetMotors(0, 255, 0, 0, 0);     (pad 1: heavy motor full)
 *
 * The motors keep running at the levels given until the next call; pass
 * all zeros to stop them. Any pad slot works, whether or not it is mapped
 * to a lowlevel port. Not from interrupts. Xbox 360 pads have only the two
 * motors in the grips: their trigger levels are ignored.
 *
 * The first fields of UniPadInfo use the XInput layout (button bits, 0..255
 * triggers, signed 16-bit sticks with up positive), so code written for
 * XInput-style pads from other classes reads them the same way.
 */
#ifndef UNIPAD_UNIPAD_H
#define UNIPAD_UNIPAD_H

#include <exec/types.h>
#include <exec/semaphores.h>

#define UNIPADSTATE_NAME     "unipad.state"
#define UNIPADSTATE_VERSION  4      /* 2: settings after the pads, 3: us_SetMotors,
                                     4: us_PadType */
#define UNIPADSTATE_PADS     4

/* up_Buttons: XInput bit positions, plus Guide and Share */
#define UNIPADB_DPAD_UP      0x0001
#define UNIPADB_DPAD_DOWN    0x0002
#define UNIPADB_DPAD_LEFT    0x0004
#define UNIPADB_DPAD_RIGHT   0x0008
#define UNIPADB_MENU         0x0010   /* Start */
#define UNIPADB_VIEW         0x0020   /* Back */
#define UNIPADB_LTHUMB       0x0040
#define UNIPADB_RTHUMB       0x0080
#define UNIPADB_LB           0x0100
#define UNIPADB_RB           0x0200
#define UNIPADB_GUIDE        0x0400
#define UNIPADB_SHARE        0x0800   /* Xbox Series pads only */
#define UNIPADB_A            0x1000
#define UNIPADB_B            0x2000
#define UNIPADB_X            0x4000
#define UNIPADB_Y            0x8000

/* us_SetMotors: levels 0..255 for each motor (0 = off). The call uses the
   C stack convention: five 32-bit arguments on the stack, result in D0,
   D0-D1/A0-A1 may change. Returns TRUE if the pad is connected and rumble
   is switched on in the class settings, else FALSE (and nothing happens). */
typedef LONG (*UniPadSetMotorsFn)(ULONG pad,        /* slot 0..3 */
                                ULONG left,       /* heavy (low frequency) motor */
                                ULONG right,      /* light (high frequency) motor */
                                ULONG lefttrig,   /* left trigger motor */
                                ULONG righttrig); /* right trigger motor */

/* up_Battery */
#define UNIPADBATT_UNKNOWN   0xff     /* wired, or not reported yet */
#define UNIPADBATT_CRITICAL  0
#define UNIPADBATT_LOW       1
#define UNIPADBATT_MEDIUM    2
#define UNIPADBATT_FULL      3

struct UniPadInfo {
    UBYTE up_Connected;     /* 1 while a pad occupies this slot */
    UBYTE up_Port;          /* lowlevel port 0..3, 0xff = not mapped */
    UWORD up_Buttons;       /* UNIPADB_* */
    UBYTE up_LT, up_RT;     /* triggers 0..255 */
    UBYTE up_Wired;         /* 1 = USB cable, 0 = wireless */
    UBYTE up_Battery;       /* UNIPADBATT_* */
    WORD  up_LX, up_LY;     /* left stick, -32768..32767, up and right positive */
    WORD  up_RX, up_RY;     /* right stick */
    /* --- extras beyond the XInput fields --- */
    UWORD up_LT10, up_RT10; /* triggers at full resolution, 0..1023 */
    UWORD up_Vendor, up_Product;    /* the pad's USB IDs (wireless pads report theirs too) */
    ULONG up_Packets;       /* input reports received */
};

struct UniPads {
    struct SignalSemaphore us_Sem;   /* ln_Name = UNIPADSTATE_NAME */
    UWORD us_Version;                /* UNIPADSTATE_VERSION */
    UWORD us_NumPads;                /* entries in us_Pad[] */
    UWORD us_PadSize;                /* sizeof(struct UniPadInfo): 28 */
    UWORD us_Reserved;
    struct UniPadInfo us_Pad[UNIPADSTATE_PADS];
    /* --- version 2: the class settings in use --- */
    UBYTE us_DeadZone;               /* stick travel before a direction, percent */
    UBYTE us_FirePoint;              /* trigger travel that presses fire, percent */
    UBYTE us_RoundDeadZone;          /* 1 = round, 0 = square */
    UBYTE us_LeftStick;              /* 1 = left stick gives directions */
    UBYTE us_Rumble;                 /* 1 = programs may use the motors */
    UBYTE us_SlotPort[UNIPADSTATE_PADS];  /* lowlevel port of each pad slot, 0xff = none */
    UBYTE us_Reserved2;
    /* --- version 3 --- */
    UniPadSetMotorsFn us_SetMotors;    /* rumble any pad slot, see above */
    UBYTE us_Reserved3[2];
    /* --- version 4 --- */
    UBYTE us_PadType[UNIPADSTATE_PADS];   /* UNIPADTYPE_* of each slot */
};

/* us_PadType (version 4). With an older class, treat every connected pad as
   UNIPADTYPE_XBOXONE. */
#define UNIPADTYPE_NONE    0     /* no pad in this slot */
#define UNIPADTYPE_XBOXONE 1     /* Xbox One / Series pad: four motors, Share on Series pads */
#define UNIPADTYPE_X360    2     /* Xbox 360 pad: two motors, no Share */
#define UNIPADTYPE_DS3     3     /* PlayStation DualShock 3: two motors */
#define UNIPADTYPE_DS4     4     /* PlayStation DualShock 4: two motors, touchpad click as Share */
#define UNIPADTYPE_DS5     5     /* PlayStation DualSense: two motors, touchpad click as Share */

#endif
