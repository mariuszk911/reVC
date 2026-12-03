/*
 * AmigaOS display-database enumeration; see AmigaVideo.h.
 *
 * This is the loop that used to live in rwminiHostGetModes(): it selects
 * RTG truecolour modes (by depth), skips unavailable ones, dedupes by resolution and
 * keeps the mode ID so the ogles2 backend can pass it to
 * OGLES2_CCT_MODEID.
 */

#include "AmigaVideo.h"

#include <stdio.h>

#include <exec/types.h>
#include <graphics/gfx.h>
#include <graphics/gfxbase.h>
#include <graphics/displayinfo.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <inline/macros.h>

// Picasso96API.library, declared here: the toolchain ships no P96 developer
// headers. Values from libraries/Picasso96.h (P96IDA_* is a plain enum) and
// the library's LVO table (p96GetModeIDAttr = -84, Mode in d0, Attr in d1).
#define P96IDA_BYTESPERPIXEL 3
#define P96IDA_ISP96         6
static struct Library *P96Base = NULL;
#define p96GetModeIDAttr(mode, attr) \
	LP2(0x54, ULONG, p96GetModeIDAttr, ULONG, mode, d0, ULONG, attr, d1, , P96Base)

// Bits per pixel of an RTG mode ID from Picasso96 (bytes per pixel * 8), or 0
// when unknown. The display database cannot tell the formats apart on Emu68:
// each size has a LUT, a 16-bit and a 32-bit ID, all reported as 8+8+8 bits
// (24 unless P96Prefs' DepthIncludesAlpha is on), and ogles2 opens only the
// 32-bit one. Bytes per pixel does not depend on that setting.
int
amigaVideoModeBits(unsigned long modeID)
{
	static bool tried = false;
	if(!tried){
		tried = true;
		P96Base = OpenLibrary((CONST_STRPTR)"Picasso96API.library", 2);
	}
	if(P96Base == NULL || !p96GetModeIDAttr((ULONG)modeID, P96IDA_ISP96))
		return 0;
	return (int)p96GetModeIDAttr((ULONG)modeID, P96IDA_BYTESPERPIXEL) * 8;
}

extern "C" void amiga_boot_log(const char *s);

int
amigaVideoGetModes(AmigaVideoMode *modes, int max, int minDepth)
{
	ULONG modeID;
	int entries = 0;
	int n = 0;
	bool truncated = false;
	char buf[176];
	int bits[AMIGA_VIDEO_MAX_MODES];

	if(modes == NULL || max <= 0 || GfxBase == NULL)
		return 0;

	if(max > AMIGA_VIDEO_MAX_MODES)
		max = AMIGA_VIDEO_MAX_MODES;

	// The graphics display database is the same list ScreenMode prefs walks.
	// It holds one entry per depth/format (and per board), so several entries
	// share a resolution. Both backends render in 32-bit and key their mode
	// lists by width x height, so collapse duplicates here; otherwise they
	// spend the caller's budget before the real list is built.
	for(modeID = NextDisplayInfo(INVALID_ID); modeID != INVALID_ID;
	    modeID = NextDisplayInfo(modeID)){
		struct DisplayInfo di;
		struct DimensionInfo dim;
		int w, h, depth, i;

		if(!GetDisplayInfoData(NULL, (APTR)&di, sizeof(di), DTAG_DISP, modeID) ||
		   !GetDisplayInfoData(NULL, (APTR)&dim, sizeof(dim), DTAG_DIMS, modeID))
			continue;

		w = (int)dim.Nominal.MaxX - (int)dim.Nominal.MinX + 1;
		h = (int)dim.Nominal.MaxY - (int)dim.Nominal.MinY + 1;
		if(w <= 0 || h <= 0 || di.NotAvailable)
			continue;
		// Chipset modes (monitor IDs DEFAULT..DBLPAL, all below 0x00100000)
		// can report a 24-bit maximum on RTG-emulating setups (Emu68 lists
		// PAL 320x256 at 24 bits); ogles2/MiniGL cannot use them.
		if(!(di.PropertyFlags & DIPF_IS_FOREIGN) && modeID < 0x00100000UL)
			continue;

		// Sizes below 640x480 are unusable for the game (HUD/menus are laid
		// out for 640x480 at minimum), and odd aspect ratios are noise.
		// Dropping them here, before the list is capped, keeps systems with
		// hundreds of RTG modes from filling the AMIGA_VIDEO_MAX_MODES budget
		// with unusable sizes and losing the real ones.
		if(w < AMIGA_VIDEO_MIN_WIDTH || h < AMIGA_VIDEO_MIN_HEIGHT)
			continue;
		// Only common display aspect ratios (4:3, 5:4, 16:9, 16:10, 21:9),
		// within 3% so 1366x768, 2560x1080 and 3440x1440 still match.
		{
			static const int ratios[][2] = { {4,3}, {5,4}, {16,9}, {16,10}, {21,9} };
			bool ok = false;
			for(unsigned r = 0; r < sizeof(ratios)/sizeof(ratios[0]); r++){
				long diff = (long)w * ratios[r][1] - (long)h * ratios[r][0];
				if(diff < 0)
					diff = -diff;
				if(diff * 100 <= 3L * h * ratios[r][0]){
					ok = true;
					break;
				}
			}
			if(!ok)
				continue;
		}

		// A mode qualifies when either the advertised component widths or
		// the database's maximum depth reaches the backend's requirement.
		// DIPF_IS_FOREIGN is not required: not every RTG driver sets it
		// (Emu68's VideoCore modes lack it, which left the list empty).
		if(di.RedBits + di.GreenBits + di.BlueBits < minDepth &&
		   dim.MaxDepth < minDepth)
			continue;

		entries++;

		// One entry per resolution: keep the ID with the widest pixel
		// format (Emu68 lists each size as LUT, 16-bit and 32-bit IDs and
		// only the 32-bit one opens a GLES2 screen).
		int rgb = amigaVideoModeBits(modeID);
		if(rgb == 0)
			rgb = di.RedBits + di.GreenBits + di.BlueBits;
		else if(rgb < minDepth)
			continue;	// a LUT/hicolour ID of an RTG size
		for(i = 0; i < n; i++)
			if(modes[i].width == w && modes[i].height == h)
				break;
		if(i < n){
			if(rgb > bits[i]){
				bits[i] = rgb;
				modes[i].modeID = (unsigned long)modeID;
			}
			continue;	// same resolution, already listed
		}

		if(n >= max){
			truncated = true;
			continue;
		}

		// Keep the returned list ascending by area, then width, so the
		// frontend and psSelectDevice() see a stable order regardless of how
		// the database enumerates its entries.
		depth = dim.MaxDepth;
		if(depth < di.RedBits + di.GreenBits + di.BlueBits)
			depth = di.RedBits + di.GreenBits + di.BlueBits;

		i = n;
		while(i > 0 && (modes[i - 1].width * modes[i - 1].height > w * h ||
		                (modes[i - 1].width * modes[i - 1].height == w * h &&
		                 modes[i - 1].width > w))){
			modes[i] = modes[i - 1];
			bits[i] = bits[i - 1];
			i--;
		}
		modes[i].width = w;
		modes[i].height = h;
		modes[i].modeID = (unsigned long)modeID;
		modes[i].depth = depth;
		bits[i] = rgb;
		n++;
	}

	for(int i = 0; i < n; i++){
		snprintf(buf, sizeof(buf), "displaydb:   %dx%d depth %d rgb %d id 0x%08lx",
		         modes[i].width, modes[i].height, modes[i].depth, bits[i], modes[i].modeID);
		amiga_boot_log(buf);
	}
	snprintf(buf, sizeof(buf),
	         "displaydb: %d RTG truecolour mode%s at >=%d bits, %d unique size%s%s",
	         entries, entries == 1 ? "" : "s", minDepth,
	         n, n == 1 ? "" : "s", truncated ? " (truncated)" : "");
	amiga_boot_log(buf);

	return n;
}
