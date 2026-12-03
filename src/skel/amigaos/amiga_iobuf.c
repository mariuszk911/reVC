/*
 * amiga_iobuf.c - cache-line-owning stdio read buffers (AmigaOS).
 *
 * libnix gives every FILE a malloc(BUFSIZ) buffer and refills it with
 * Read(fd, buf, BUFSIZ). On Emu68 the storage driver DMAs into the caller's
 * memory and the DMA is not cache-coherent: when the first or last cache line
 * of the destination is shared with another allocation that some other task
 * writes while the transfer is in flight, the CPU's write-back clobbers the
 * edge of the DMA'd data (seen as 1..56 corrupt bytes at the end of gta3.img
 * RAM-cache pages, see amiga_stream.c). A malloc'd stdio buffer has exactly
 * that layout, so read streams get a line-aligned, line-padded buffer of the
 * same size instead. Behaviour is otherwise unchanged (same 1 KB refills).
 *
 * Hooked with the linker: build/amigaos passes -Wl,--wrap=fopen
 * -Wl,--wrap=fclose, so every fopen/fclose in the game, the audio code and
 * librw goes through here without touching the call sites. Only plain read
 * modes are affected ("r", "rb"); write/update streams keep libnix's buffer
 * (a DMA read from memory cannot be corrupted by a shared line).
 */
#if defined(AMIGAOS)

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>

#include <stdio.h>
#include <string.h>

#define AMIOBUF_SIZE	1024UL	/* same as libnix BUFSIZ: no change in I/O pattern */
#define AMIOBUF_LINE	64UL	/* ARM cache line */
#define AMIOBUF_SLOTS	256

extern FILE *__real_fopen(const char *name, const char *mode);
extern int __real_fclose(FILE *fp);

static struct {
	FILE *fp;
	void *raw;		/* AllocVec pointer */
} gSlots[AMIOBUF_SLOTS];

static void
amIoBufAttach(FILE *fp)
{
	unsigned char *raw, *buf;
	int i, slot = -1;

	raw = (unsigned char *)AllocVec(AMIOBUF_SIZE + 2 * AMIOBUF_LINE, MEMF_PUBLIC);
	if (raw == NULL)
		return;
	/* AMIOBUF_SIZE is a multiple of the line size, so both ends are aligned and
	 * the padding keeps neighbours out of the first and last line. */
	buf = (unsigned char *)(((unsigned long)raw + AMIOBUF_LINE - 1) & ~(AMIOBUF_LINE - 1));

	Forbid();
	for (i = 0; i < AMIOBUF_SLOTS; i++) {
		if (gSlots[i].fp == NULL) {
			slot = i;
			gSlots[i].fp = fp;
			gSlots[i].raw = raw;
			break;
		}
	}
	Permit();
	if (slot < 0 || setvbuf(fp, (char *)buf, _IOFBF, AMIOBUF_SIZE) != 0) {
		if (slot >= 0) {
			Forbid();
			gSlots[slot].fp = NULL;
			gSlots[slot].raw = NULL;
			Permit();
		}
		FreeVec(raw);
	}
}

FILE *
__wrap_fopen(const char *name, const char *mode)
{
	FILE *fp = __real_fopen(name, mode);

	if (fp != NULL && mode != NULL && mode[0] == 'r' && strchr(mode, '+') == NULL)
		amIoBufAttach(fp);
	return fp;
}

int
__wrap_fclose(FILE *fp)
{
	void *raw = NULL;
	int i, ret;

	Forbid();
	for (i = 0; i < AMIOBUF_SLOTS; i++) {
		if (gSlots[i].fp == fp && fp != NULL) {
			raw = gSlots[i].raw;
			gSlots[i].fp = NULL;
			gSlots[i].raw = NULL;
			break;
		}
	}
	Permit();

	ret = __real_fclose(fp);
	if (raw != NULL)
		FreeVec(raw);	/* libnix does not free a buffer it did not malloc */
	return ret;
}

#endif /* AMIGAOS */
