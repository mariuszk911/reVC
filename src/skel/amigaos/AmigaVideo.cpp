/*
 * AmigaOS display-database enumeration; see AmigaVideo.h.
 *
 * This is the loop that used to live in rwminiHostGetModes(): it selects
 * foreign (RTG) truecolour modes, filters by depth, dedupes by resolution and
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

extern "C" void amiga_boot_log(const char *s);

int
amigaVideoGetModes(AmigaVideoMode *modes, int max, int minDepth)
{
	ULONG modeID;
	int entries = 0;
	int n = 0;
	bool truncated = false;
	char buf[176];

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
		if(!(di.PropertyFlags & DIPF_IS_FOREIGN) || w <= 0 || h <= 0)
			continue;

		// A mode qualifies when either the advertised component widths or
		// the database's maximum depth reaches the backend's requirement.
		if(di.RedBits + di.GreenBits + di.BlueBits < minDepth &&
		   dim.MaxDepth < minDepth)
			continue;

		entries++;

		for(i = 0; i < n; i++)
			if(modes[i].width == w && modes[i].height == h)
				break;
		if(i < n)
			continue;	// same resolution, already listed

		if(n >= max){
			truncated = true;
			continue;
		}

		// Keep the returned list ascending by area, then width, so the
		// frontend and psSelectDevice() see a stable order regardless of how
		// the database enumerates its entries. The mode ID is the first
		// qualifying entry for this resolution.
		depth = dim.MaxDepth;
		if(depth < di.RedBits + di.GreenBits + di.BlueBits)
			depth = di.RedBits + di.GreenBits + di.BlueBits;

		i = n;
		while(i > 0 && (modes[i - 1].width * modes[i - 1].height > w * h ||
		                (modes[i - 1].width * modes[i - 1].height == w * h &&
		                 modes[i - 1].width > w))){
			modes[i] = modes[i - 1];
			i--;
		}
		modes[i].width = w;
		modes[i].height = h;
		modes[i].modeID = (unsigned long)modeID;
		modes[i].depth = depth;
		n++;
	}

	snprintf(buf, sizeof(buf),
	         "displaydb: %d RTG truecolour mode%s at >=%d bits, %d unique size%s%s",
	         entries, entries == 1 ? "" : "s", minDepth,
	         n, n == 1 ? "" : "s", truncated ? " (truncated)" : "");
	amiga_boot_log(buf);

	return n;
}
