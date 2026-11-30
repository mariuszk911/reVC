#ifndef __GTA_AMIGA_VIDEO_H__
#define __GTA_AMIGA_VIDEO_H__

/*
 * AmigaOS graphics.library display-database enumeration, shared by the MiniGL
 * and ogles2 hosts. Fork-only; see docs/amigaos-port.md.
 *
 * The database lists one entry per depth/format (and per board), so the same
 * resolution appears several times. The helper keeps the first entry that
 * satisfies `minDepth`, dedupes by (width, height), and sorts by area/width so
 * the caller sees a stable list.
 */

#define AMIGA_VIDEO_MAX_MODES 64

struct AmigaVideoMode
{
	int width;
	int height;
	unsigned long modeID;	/* graphics.library display mode ID */
	int depth;		/* advertised maximum depth */
};

/* Fill modes[0..max-1] and return the count. minDepth is 24 for the MiniGL
 * backend and 32 for ogles2 (which needs a 32-bit RTG mode). */
int amigaVideoGetModes(AmigaVideoMode *modes, int max, int minDepth);

#endif /* __GTA_AMIGA_VIDEO_H__ */
