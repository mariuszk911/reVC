/*
 * memcopy_test.c - isolate the gta3.img RAM-cache corruption (REVC_IMGVERIFY
 * showed cache-served blocks differing from the disk, first bad byte ~52 bytes
 * before the end of a 2048-byte sector).
 *
 * Standalone, no game code. Answers: is it CopyMem / the CPU data cache / the
 * file system under Emu68, or is it the game's cache code?
 *
 *   T1  memory only: CopyMem vs memcpy vs byte loop, source/destination
 *       alignments 0..15, lengths that are multiples of 2048.
 *   T2  disk repeatability: the same file range read twice must be identical.
 *   T4  Read() straight into buffers of alignment 0..64 bytes, compared with a
 *       4096-aligned reference read (DMA into a partial CPU cache line).
 *   T3  the game's cache path: 128 KB pages Read() into AllocMem'd Fast RAM,
 *       random sector-aligned blocks assembled from the pages with CopyMem /
 *       memcpy / byte loop into a 2048-aligned buffer, compared with a direct
 *       Seek+Read of the same range. On a mismatch the buffer is compared again
 *       after CacheClearU() (a CPU data-cache coherency problem would vanish),
 *       and the cache page is compared with the direct read (cache fill bad).
 *
 * Usage: memcopy_test [file] [blocks]
 *   file    default WORK:revc_pistorm3d/models/gta3.img
 *   blocks  T3 iterations per method (default 3000)
 *
 * Exit status 0 = all tests passed, 1 = a mismatch was found.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE_SHIFT	17
#define PAGE_SIZE	(1UL << PAGE_SHIFT)
#define SECTOR		2048UL
#define MAX_PAGES	4096
#define MAX_BLOCK_SEC	256		/* 512 KB */

static unsigned long rngState = 12345UL;

static unsigned long
rnd(void)
{
	rngState = rngState * 1103515245UL + 12345UL;
	return (rngState >> 8) & 0x00ffffffUL;
}

enum { M_COPYMEM = 0, M_MEMCPY, M_BYTELOOP, M_COUNT };
static const char *methodName[M_COUNT] = { "CopyMem", "memcpy", "byte loop" };

static void
doCopy(int method, const UBYTE *src, UBYTE *dst, unsigned long n)
{
	unsigned long i;

	switch (method) {
	case M_COPYMEM:
		CopyMem((APTR)src, (APTR)dst, n);
		break;
	case M_MEMCPY:
		memcpy(dst, src, n);
		break;
	default:
		for (i = 0; i < n; i++)
			dst[i] = src[i];
		break;
	}
}

/* First differing index, or n if equal. */
static unsigned long
firstDiff(const UBYTE *a, const UBYTE *b, unsigned long n)
{
	unsigned long i;

	for (i = 0; i < n; i++)
		if (a[i] != b[i])
			return i;
	return n;
}

static unsigned long
countDiff(const UBYTE *a, const UBYTE *b, unsigned long n)
{
	unsigned long i, c = 0;

	for (i = 0; i < n; i++)
		if (a[i] != b[i])
			c++;
	return c;
}

static int failed;

/* ------------------------------------------------------------------ T1 */

static int
testMemory(void)
{
	const unsigned long maxLen = 262144UL;
	const unsigned long lens[] = { 2048, 4096, 8192, 65536, 131072, 262144 };
	UBYTE *srcBase, *dstBase, *ref;
	unsigned long i, bad = 0, runs = 0;
	int m, sa, da, li;

	srcBase = (UBYTE *)AllocMem(maxLen + 64, MEMF_FAST);
	dstBase = (UBYTE *)AllocMem(maxLen + 64, MEMF_FAST);
	ref = (UBYTE *)AllocMem(maxLen + 64, MEMF_FAST);
	if (!srcBase || !dstBase || !ref) {
		printf("T1: out of memory\n");
		if (srcBase) FreeMem(srcBase, maxLen + 64);
		if (dstBase) FreeMem(dstBase, maxLen + 64);
		if (ref) FreeMem(ref, maxLen + 64);
		return 1;
	}
	for (i = 0; i < maxLen + 64; i++)
		srcBase[i] = (UBYTE)(rnd() >> 3);

	printf("T1 memory-only copy (src/dst alignment 0..15, lengths 2K..256K)\n");
	for (m = 0; m < M_COUNT; m++) {
		unsigned long mbad = 0;

		for (li = 0; li < (int)(sizeof(lens) / sizeof(lens[0])); li++) {
			unsigned long n = lens[li];

			for (sa = 0; sa < 16; sa++) {
				for (da = 0; da < 16; da++) {
					unsigned long d;

					memset(dstBase, 0xAA, maxLen + 64);
					memset(ref, 0xAA, maxLen + 64);
					/* reference: plain byte loop through volatile */
					{
						volatile const UBYTE *s = srcBase + sa;
						volatile UBYTE *r = ref + da;
						for (i = 0; i < n; i++)
							r[i] = s[i];
					}
					doCopy(m, srcBase + sa, dstBase + da, n);
					runs++;
					d = firstDiff(dstBase, ref, maxLen + 64);
					if (d < maxLen + 64) {
						if (mbad < 5)
							printf("  FAIL %s len %lu src+%d dst+%d: first bad idx %lu (dst-relative %ld, mod 2048 = %ld)\n",
							       methodName[m], n, sa, da, d,
							       (long)d - da, ((long)d - da) % 2048L);
						mbad++;
					}
				}
			}
		}
		printf("  %-10s: %lu bad of %lu\n", methodName[m], mbad,
		       (unsigned long)(sizeof(lens) / sizeof(lens[0])) * 256UL);
		bad += mbad;
	}
	FreeMem(srcBase, maxLen + 64);
	FreeMem(dstBase, maxLen + 64);
	FreeMem(ref, maxLen + 64);
	printf("T1 %s (%lu copies)\n\n", bad ? "FAILED" : "ok", runs);
	return bad != 0;
}

/* ------------------------------------------------------------------ T2 */

static int
testDiskRepeat(BPTR fh, unsigned long size)
{
	const unsigned long n = 524288UL;
	UBYTE *a = (UBYTE *)AllocMem(n, MEMF_FAST);
	UBYTE *b = (UBYTE *)AllocMem(n, MEMF_FAST);
	unsigned long iter, bad = 0;

	printf("T2 disk repeatability (same 512 KB range read twice)\n");
	if (!a || !b) {
		printf("T2: out of memory\n");
		if (a) FreeMem(a, n);
		if (b) FreeMem(b, n);
		return 1;
	}
	for (iter = 0; iter < 200; iter++) {
		unsigned long off = ((rnd() % ((size - n) / SECTOR))) * SECTOR;

		if (Seek(fh, (LONG)off, OFFSET_BEGINNING) == -1 || Read(fh, a, (LONG)n) != (LONG)n ||
		    Seek(fh, (LONG)off, OFFSET_BEGINNING) == -1 || Read(fh, b, (LONG)n) != (LONG)n) {
			printf("  read error at %lu\n", off);
			bad++;
			break;
		}
		if (memcmp(a, b, n) != 0) {
			unsigned long d = firstDiff(a, b, n);

			if (bad < 5)
				printf("  FAIL off %lu: first diff +%lu (mod 2048 = %lu)\n", off, d, d % 2048UL);
			bad++;
		}
	}
	FreeMem(a, n);
	FreeMem(b, n);
	printf("T2 %s (%lu of 200 differ)\n\n", bad ? "FAILED" : "ok", bad);
	return bad != 0;
}

/* ------------------------------------------------------------------ T3 */

static UBYTE *gPages[MAX_PAGES];

static int
fillPage(BPTR fh, unsigned long size, unsigned long p)
{
	unsigned long start = p << PAGE_SHIFT;
	unsigned long plen = (size - start < PAGE_SIZE) ? size - start : PAGE_SIZE;
	UBYTE *mem;

	if (gPages[p])
		return 1;
	mem = (UBYTE *)AllocMem(plen, MEMF_FAST);
	if (!mem)
		return 0;
	if (Seek(fh, (LONG)start, OFFSET_BEGINNING) == -1 || Read(fh, mem, (LONG)plen) != (LONG)plen) {
		FreeMem(mem, plen);
		return 0;
	}
	gPages[p] = mem;
	return 1;
}

/* Assemble [off, off+len) from the pages with the given method (the game's amCacheRead). */
static int
cacheRead(BPTR fh, unsigned long size, int method, UBYTE *dst, unsigned long off, unsigned long len)
{
	unsigned long end = off + len, p;

	for (p = off >> PAGE_SHIFT; p <= (end - 1) >> PAGE_SHIFT; p++)
		if (!fillPage(fh, size, p))
			return 0;
	for (p = off >> PAGE_SHIFT; p <= (end - 1) >> PAGE_SHIFT; p++) {
		unsigned long ps = p << PAGE_SHIFT;
		unsigned long s = (off > ps) ? off : ps;
		unsigned long e = (end < ps + PAGE_SIZE) ? end : ps + PAGE_SIZE;

		doCopy(method, gPages[p] + (s - ps), dst + (s - off), e - s);
	}
	return 1;
}

static int
testCache(BPTR fh, unsigned long size, unsigned long blocks)
{
	UBYTE *dstRaw = (UBYTE *)AllocMem(MAX_BLOCK_SEC * SECTOR + SECTOR, MEMF_ANY);
	UBYTE *refRaw = (UBYTE *)AllocMem(MAX_BLOCK_SEC * SECTOR + SECTOR, MEMF_ANY);
	UBYTE *dst, *ref;
	unsigned long totalBad = 0;
	int m;

	printf("T3 cache path replica (%lu blocks per method, 128 KB pages)\n", blocks);
	if (!dstRaw || !refRaw) {
		printf("T3: out of memory\n");
		if (dstRaw) FreeMem(dstRaw, MAX_BLOCK_SEC * SECTOR + SECTOR);
		if (refRaw) FreeMem(refRaw, MAX_BLOCK_SEC * SECTOR + SECTOR);
		return 1;
	}
	dst = (UBYTE *)(((unsigned long)dstRaw + SECTOR - 1) & ~(SECTOR - 1));
	ref = (UBYTE *)(((unsigned long)refRaw + SECTOR - 1) & ~(SECTOR - 1));

	for (m = 0; m < M_COUNT; m++) {
		unsigned long i, bad = 0, fixedByCacheClear = 0, cacheBad = 0, hist[8], nonFill = 0;

		memset(hist, 0, sizeof(hist));
		rngState = 777UL;	/* same blocks for every method */
		for (i = 0; i < blocks; i++) {
			unsigned long nsec = 1 + rnd() % MAX_BLOCK_SEC;
			unsigned long maxStart = size / SECTOR - nsec;
			unsigned long off = (rnd() % (maxStart + 1)) * SECTOR;
			unsigned long len = nsec * SECTOR;
			unsigned long d;

			memset(dst, 0x55, len);
			if (!cacheRead(fh, size, m, dst, off, len)) {
				nonFill++;
				continue;
			}
			if (Seek(fh, (LONG)off, OFFSET_BEGINNING) == -1 || Read(fh, ref, (LONG)len) != (LONG)len) {
				printf("  direct read failed at %lu\n", off);
				bad++;
				continue;
			}
			d = firstDiff(dst, ref, len);
			if (d < len) {
				unsigned long nd = countDiff(dst, ref, len);
				int cleared, pageBad = 0;
				unsigned long p;

				bad++;
				hist[(d % SECTOR) / 256]++;
				/* was the cached page itself wrong? */
				for (p = off >> PAGE_SHIFT; p <= (off + len - 1) >> PAGE_SHIFT; p++) {
					unsigned long ps = p << PAGE_SHIFT;
					unsigned long s = (off > ps) ? off : ps;
					unsigned long e = (off + len < ps + PAGE_SIZE) ? off + len : ps + PAGE_SIZE;

					if (memcmp(gPages[p] + (s - ps), ref + (s - off), e - s) != 0)
						pageBad = 1;
				}
				CacheClearU();
				cleared = (firstDiff(dst, ref, len) == len);
				if (cleared)
					fixedByCacheClear++;
				if (pageBad)
					cacheBad++;
				if (bad <= 5)
					printf("  FAIL %-9s off %lu len %lu: first +%lu (sec offset %lu) ndiff %lu page %s, after CacheClearU %s\n",
					       methodName[m], off, len, d, d % SECTOR, nd,
					       pageBad ? "BAD(!=disk)" : "ok(==disk)",
					       cleared ? "OK" : "still bad");
			}
		}
		printf("  %-10s: %lu bad of %lu (cache page != disk: %lu, fixed by CacheClearU: %lu, no-fill skips: %lu)\n",
		       methodName[m], bad, blocks, cacheBad, fixedByCacheClear, nonFill);
		if (bad)
			printf("             first-bad offset within sector, 256-byte buckets: %lu %lu %lu %lu %lu %lu %lu %lu\n",
			       hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7]);
		totalBad += bad;
	}
	{
		unsigned long p;

		for (p = 0; p < MAX_PAGES; p++)
			if (gPages[p]) {
				unsigned long start = p << PAGE_SHIFT;
				unsigned long plen = (size - start < PAGE_SIZE) ? size - start : PAGE_SIZE;

				FreeMem(gPages[p], plen);
				gPages[p] = NULL;
			}
	}
	FreeMem(dstRaw, MAX_BLOCK_SEC * SECTOR + SECTOR);
	FreeMem(refRaw, MAX_BLOCK_SEC * SECTOR + SECTOR);
	printf("T3 %s\n\n", totalBad ? "FAILED" : "ok");
	return totalBad != 0;
}

/* ------------------------------------------------------------------ T4 */

/* Read() into destinations of every small alignment. A file system / storage
 * driver that DMAs straight into the caller's buffer can corrupt the bytes
 * that share a CPU cache line with the unaligned head or tail of the buffer.
 * The reference read goes to a 4096-aligned buffer. */
static int
testReadAlign(BPTR fh, unsigned long size)
{
	static const unsigned long lens[] = { 32768UL, 131072UL };
	static const int aligns[] = { 0, 1, 2, 3, 4, 8, 12, 16, 20, 24, 32, 40, 48, 56, 60, 64 };
	const unsigned long maxLen = 131072UL;
	UBYTE *rawD = (UBYTE *)AllocMem(maxLen + 4096 + 128, MEMF_FAST);
	UBYTE *rawR = (UBYTE *)AllocMem(maxLen + 4096, MEMF_FAST);
	UBYTE *dst, *ref;
	unsigned long bad = 0;
	int li, ai, rep;

	printf("T4 Read() into destinations of different alignment (Fast RAM)\n");
	if (!rawD || !rawR) {
		printf("T4: out of memory\n");
		if (rawD) FreeMem(rawD, maxLen + 4096 + 128);
		if (rawR) FreeMem(rawR, maxLen + 4096);
		return 1;
	}
	dst = (UBYTE *)(((unsigned long)rawD + 4095) & ~4095UL);
	ref = (UBYTE *)(((unsigned long)rawR + 4095) & ~4095UL);

	for (li = 0; li < 2; li++) {
		unsigned long n = lens[li];

		for (ai = 0; ai < (int)(sizeof(aligns) / sizeof(aligns[0])); ai++) {
			unsigned long abad = 0;

			for (rep = 0; rep < 40; rep++) {
				unsigned long off = (rnd() % ((size - n) / SECTOR)) * SECTOR;
				UBYTE *d = dst + aligns[ai];
				unsigned long first;

				memset(dst, 0x5A, maxLen + 128);
				if (Seek(fh, (LONG)off, OFFSET_BEGINNING) == -1 || Read(fh, ref, (LONG)n) != (LONG)n ||
				    Seek(fh, (LONG)off, OFFSET_BEGINNING) == -1 || Read(fh, d, (LONG)n) != (LONG)n) {
					printf("  read error at %lu\n", off);
					abad++;
					break;
				}
				first = firstDiff(d, ref, n);
				if (first < n) {
					if (abad < 2)
						printf("  FAIL len %6lu align %2d: off %lu first bad +%lu (sec off %lu) ndiff %lu\n",
						       n, aligns[ai], off, first, first % SECTOR, countDiff(d, ref, n));
					abad++;
				}
			}
			if (abad)
				printf("  len %6lu align %2d: %lu of 40 reads corrupted\n", n, aligns[ai], abad);
			bad += abad;
		}
	}
	FreeMem(rawD, maxLen + 4096 + 128);
	FreeMem(rawR, maxLen + 4096);
	printf("T4 %s\n\n", bad ? "FAILED (Read() into unaligned buffers corrupts data)" : "ok");
	return bad != 0;
}

int
main(int argc, char **argv)
{
	const char *path = (argc > 1) ? argv[1] : "WORK:revc_pistorm3d/models/gta3.img";
	unsigned long blocks = (argc > 2) ? strtoul(argv[2], NULL, 10) : 3000UL;
	BPTR fh;
	unsigned long size;

	printf("memcopy_test: %s\n", path);
	printf("free Fast RAM: %lu MB\n\n", (unsigned long)(AvailMem(MEMF_FAST) >> 20));

	failed |= testMemory();

	fh = Open((STRPTR)path, MODE_OLDFILE);
	if (!fh) {
		printf("cannot open %s (IoErr %ld); T2/T3 skipped\n", path, (long)IoErr());
		return failed ? 1 : 5;
	}
	if (Seek(fh, 0, OFFSET_END) == -1) {
		printf("seek failed\n");
		Close(fh);
		return 5;
	}
	size = (unsigned long)Seek(fh, 0, OFFSET_BEGINNING);
	printf("file size %lu bytes\n\n", size);
	if (size < 4UL * 1024UL * 1024UL || size / PAGE_SIZE >= MAX_PAGES) {
		printf("file size unsuitable (need 4 MB .. 512 MB)\n");
		Close(fh);
		return 5;
	}

	failed |= testDiskRepeat(fh, size);
	failed |= testReadAlign(fh, size);
	failed |= testCache(fh, size, blocks);
	Close(fh);

	printf("RESULT: %s\n", failed ? "MISMATCH FOUND" : "all ok");
	return failed ? 1 : 0;
}
