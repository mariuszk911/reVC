/*
 * amiga_stream.c - AmigaOS asynchronous CdStream backend (scope 1).
 *
 * A background Exec Process (created with CreateNewProcTags, verified by
 * tests/amigaos/spawn_spike.c) performs the blocking dos.library reads while the
 * main task keeps rendering. The handshake is signal-only: the loader owns its
 * own request signal, and a MsgPort is deliberately NOT used (a port created on
 * the main task would PutMsg-signal main, not the loader).
 *
 * DELIBERATELY libnix/stdio-free: this file must not call malloc/printf/debug()
 * from the loader, because re3_debug() shares a global buffer and amigaRawWrite()
 * shares fds *and* the serial IOExtSer (amigaos.cpp). Only exec/dos and the plain
 * shared counters in gCtx are touched from the loader task.
 *
 * Compiled automatically by build/amigaos/{Makefile,build.py} (every .c under src).
 */
#if defined(AMIGAOS)

#include <exec/types.h>
#include <exec/tasks.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include <string.h>

#include "AmigaStreamAsync.h"
#include "StreamChannel.h"
#include "PathNormalize.h"

#define AM_MAX_CHANNELS	8
#define AM_MAX_IMAGES	8
#define AM_LOADER_STACK	16384
#define AM_PATH_MAX	512

/* Compiler barrier for the main<->loader handoff: order the shared-field
 * publishes before the Signal that releases them (and the reads after the Wait
 * that acquires them), so correctness does not rely on Signal/Wait never being
 * inlined. The CPU is single-core, so no CPU-level fence is needed. */
#define AM_BARRIER() __asm__ __volatile__("" ::: "memory")

/*
 * RAM-resident IMG cache (Phase 1A of the streaming latency plan). Only image 0
 * (gta3.img) is cached, in AM_PAGE_SIZE pages that are read from disk on first
 * touch (whole aligned page = read-ahead) and then served by CopyMem. It is used
 * only for requests flagged useCache, which CdStreamRead sets unless the user
 * set REVC_IMGCACHE=0. Pages are never evicted; a
 * page is only allocated while free Fast RAM stays above AM_CACHE_RESERVE, and
 * the whole cache is disabled up front if the image would not fit above it.
 * Anything the cache cannot serve falls back to the plain disk read.
 */
#define AM_PAGE_SHIFT		17
#define AM_PAGE_SIZE		(1UL << AM_PAGE_SHIFT)
#define AM_MAX_PAGES		4096		/* up to a 512 MB image */
#define AM_CACHE_RETRY		256		/* refused fills before trying to add pages again */
#define AM_CACHE_RESERVE	(400UL * 1024UL * 1024UL)

struct AmStreamImage
{
	BPTR fh;		/* 0 = unused */
	unsigned long size;
};

struct AmStreamRequest
{
	/* pending is written LAST by the main task (after all payload fields) and
	 * cleared by the loader. The loader selects work by `pending`, not by the
	 * channel's SC_QUEUED state, so a scan can never pick up a channel whose
	 * request fields are still being written. */
	volatile int pending;
	struct StreamChannel *volatile chan;
	volatile int img;
	void *volatile buf;
	volatile unsigned long byteOff;
	volatile unsigned long byteLen;
	volatile int useCache;
};

struct AmStreamCtx
{
	struct Task *mainTask;
	struct Task *loaderTask;
	BYTE mainReadySig;
	BYTE reqSig;
	BYTE doneSig;
	BYTE exitSig;		/* main-owned; loader's last action before it dies */
	volatile LONG quit;
	volatile LONG loaderExited;
	volatile ULONG readCount;
	volatile ULONG errorCount;
	volatile ULONG byteCount;
	volatile LONG lastIoErr;
};

static struct AmStreamImage gImages[AM_MAX_IMAGES];
static int gNumImages;
static struct AmStreamCtx gCtx;
static struct AmStreamRequest gReq[AM_MAX_CHANNELS];
static int gStarted;
static int gLoaderUp;

/* Cache pages are filled by Read(), i.e. by DMA from the storage driver. A page
 * must own every CPU cache line it touches: if its head or tail shares a line
 * with another allocation (AllocMem is only 8-byte aligned), the CPU writing
 * the neighbour makes the line dirty and the write-back (or the invalidate)
 * clobbers the DMA'd bytes at the page edge. Observed on Emu68: the last
 * 1..56 bytes of a page differed from the disk. So pages are allocated with
 * AM_CACHELINE padding on both sides and aligned to a line. */
#define AM_CACHELINE		64UL
#define AM_PAGE_PAD		(2UL * AM_CACHELINE)
static UBYTE *gPages[AM_MAX_PAGES];		/* line-aligned data */
static UBYTE *gPageRaw[AM_MAX_PAGES];		/* AllocMem pointer, for FreeMem */
static int gCacheState;		/* 0 untested, 1 on, -1 disabled (RAM or no Fast) */
static int gCacheFull;		/* free Fast RAM hit the reserve or an allocation failed: pause adding pages */
static unsigned long gFullMisses;	/* fills refused while paused; retried every AM_CACHE_RETRY */
static volatile ULONG gCachePages;
static volatile ULONG gCacheHitBytes;
static volatile ULONG gCacheFillBytes;
static volatile ULONG gCacheFallbacks;

/* REVC_IMGVERIFY: scratch buffers come from amVerifyAlloc() (line-owning
 * AllocMem), never BSS or the stack: a Read() destination must not share a
 * cache line with other data. */
#define AM_VERIFY_CHUNK	32768
static UBYTE *gVerBuf;
static UBYTE *gVerRaw[3];
static volatile int gVerify;
static volatile ULONG gVerChecked;
static volatile ULONG gVerMismatch;
static volatile ULONG gVerBadOff;
static UBYTE *gVerCache;
/* Detail of the latest mismatch: block offset/length, first and last differing
 * byte relative to the block, count of differing bytes in the chunk, and flags
 * (1: cache page != disk, 2: destination buffer != cache page). */
static volatile ULONG gVerDetail[6];
static UBYTE *gVerBuf2;
static volatile ULONG gFillChecked;	/* pages verified right after the fill */
static volatile ULONG gFillBad;		/* ... of which differed from a re-read */
static volatile ULONG gFillBadOff;
/* Verify scratch buffers: same padded, line-aligned AllocMem treatment as the
 * cache pages, so the check does not share cache lines with other data. */
static int
amVerifyAlloc(void)
{
	int i;
	UBYTE **dst[3];

	if (gVerBuf != NULL)
		return 1;
	dst[0] = &gVerBuf;
	dst[1] = &gVerBuf2;
	dst[2] = &gVerCache;
	for (i = 0; i < 3; i++) {
		gVerRaw[i] = (UBYTE *)AllocMem(AM_VERIFY_CHUNK + AM_PAGE_PAD, MEMF_FAST);
		if (gVerRaw[i] == NULL)
			return 0;
	}
	for (i = 0; i < 3; i++)
		*dst[i] = (UBYTE *)(((unsigned long)gVerRaw[i] + AM_CACHELINE - 1) & ~(AM_CACHELINE - 1));
	return 1;
}


/* Copy [off, off+n) out of the (resident) cache pages. 0 if a page is missing. */
static int
amVerifyCacheCopy(UBYTE *dst, unsigned long off, unsigned long n)
{
	unsigned long end = off + n, p;

	for (p = off >> AM_PAGE_SHIFT; p <= (end - 1) >> AM_PAGE_SHIFT; p++) {
		unsigned long ps = p << AM_PAGE_SHIFT;
		unsigned long s = (off > ps) ? off : ps;
		unsigned long e = (end < ps + AM_PAGE_SIZE) ? end : ps + AM_PAGE_SIZE;

		if (gPages[p] == NULL)
			return 0;
		memcpy(dst + (s - off), gPages[p] + (s - ps), e - s);
	}
	return 1;
}

static void amStreamLoader(void);

/* Compare the cache-served block in buf with the same range read from disk. */
static void
amVerifyBlock(struct AmStreamImage *img, const UBYTE *buf,
              unsigned long off, unsigned long len)
{
	unsigned long done = 0;

	if (!amVerifyAlloc())
		return;
	gVerChecked++;
	while (done < len) {
		unsigned long n = len - done;
		unsigned long i;

		if (n > AM_VERIFY_CHUNK)
			n = AM_VERIFY_CHUNK;
		if (Seek(img->fh, (LONG)(off + done), OFFSET_BEGINNING) == -1 ||
		    Read(img->fh, gVerBuf, (LONG)n) != (LONG)n)
			return;
		if (memcmp(gVerBuf, buf + done, n) != 0) {
			unsigned long last = 0, nd = 0, flags = 0;

			for (i = 0; i < n; i++) {
				if (gVerBuf[i] != buf[done + i]) {
					last = i;
					nd++;
				}
			}
			for (i = 0; i < n && gVerBuf[i] == buf[done + i]; i++)
				;
			if (amVerifyCacheCopy(gVerCache, off + done, n)) {
				if (memcmp(gVerCache, gVerBuf, n) != 0)
					flags |= 1;
				if (memcmp(gVerCache, buf + done, n) != 0)
					flags |= 2;
			} else {
				flags |= 4;
			}
			/* Second disk read: who is wrong, the cache or the first read? */
			if (Seek(img->fh, (LONG)(off + done), OFFSET_BEGINNING) != -1 &&
			    Read(img->fh, gVerBuf2, (LONG)n) == (LONG)n) {
				if (memcmp(gVerBuf2, gVerBuf, n) != 0)
					flags |= 8;	/* disk reads are not repeatable */
				if (memcmp(gVerBuf2, buf + done, n) == 0)
					flags |= 16;	/* the 2nd read equals the cache: 1st read was bad */
			}
			gVerDetail[0] = off;
			gVerDetail[1] = len;
			gVerDetail[2] = done + i;
			gVerDetail[3] = done + last;
			gVerDetail[4] = nd;
			gVerDetail[5] = flags;
			gVerBadOff = off + done + i;
			gVerMismatch++;
			return;
		}
		done += n;
	}
}

static unsigned long
amPageLen(const struct AmStreamImage *img, unsigned long p)
{
	unsigned long start = p << AM_PAGE_SHIFT;

	return (img->size - start < AM_PAGE_SIZE) ? img->size - start : AM_PAGE_SIZE;
}

/* Make page p resident. 1 on success, 0 if it cannot be (caller reads direct). */
static int
amCacheFill(struct AmStreamImage *img, unsigned long p)
{
	unsigned long plen = amPageLen(img, p);
	UBYTE *mem, *raw;

	if (gCacheState == 0) {
		gCacheState = (AvailMem(MEMF_FAST) >= img->size + AM_CACHE_RESERVE) ? 1 : -1;
	}
	if (gCacheState < 0)
		return 0;
	/* Pausing is not permanent: memory may be freed (or a fragmented allocation
	 * succeed) later, so retry after a number of refused fills. */
	if (gCacheFull && ++gFullMisses >= AM_CACHE_RETRY) {
		gCacheFull = 0;
		gFullMisses = 0;
	}
	if (gCacheFull)
		return 0;
	if (AvailMem(MEMF_FAST) < AM_CACHE_RESERVE + plen) {
		gCacheFull = 1;
		return 0;
	}

	raw = (UBYTE *)AllocMem(plen + AM_PAGE_PAD, MEMF_FAST);
	if (raw == NULL) {
		gCacheFull = 1;
		return 0;
	}
	/* plen is a multiple of the sector size, so the end is line-aligned too. */
	mem = (UBYTE *)(((unsigned long)raw + AM_CACHELINE - 1) & ~(AM_CACHELINE - 1));
	if (Seek(img->fh, (LONG)(p << AM_PAGE_SHIFT), OFFSET_BEGINNING) == -1 ||
	    Read(img->fh, mem, (LONG)plen) != (LONG)plen) {
		gCtx.lastIoErr = IoErr();
		FreeMem(raw, plen + AM_PAGE_PAD);
		return 0;
	}
	if (gVerify && amVerifyAlloc()) {
		/* Re-read the page right after the fill; chunked through the static buffer. */
		unsigned long d = 0;

		gFillChecked++;
		while (d < plen) {
			unsigned long n = plen - d;

			if (n > AM_VERIFY_CHUNK)
				n = AM_VERIFY_CHUNK;
			if (Seek(img->fh, (LONG)((p << AM_PAGE_SHIFT) + d), OFFSET_BEGINNING) == -1 ||
			    Read(img->fh, gVerBuf2, (LONG)n) != (LONG)n)
				break;
			if (memcmp(gVerBuf2, mem + d, n) != 0) {
				unsigned long i;

				for (i = 0; i < n && gVerBuf2[i] == mem[d + i]; i++)
					;
				gFillBad++;
				gFillBadOff = (p << AM_PAGE_SHIFT) + d + i;
				break;
			}
			d += n;
		}
	}
	gPageRaw[p] = raw;
	gPages[p] = mem;
	gCachePages++;
	gCacheFillBytes += plen;
	return 1;
}

/* Serve [off, off+len) of image 0 from the cache, filling missing pages first.
 * 1 = served into dst, 0 = not served (nothing copied). */
static int
amCacheRead(struct AmStreamImage *img, UBYTE *dst, unsigned long off,
            unsigned long len)
{
	unsigned long end;
	unsigned long p0, p1;
	unsigned long p, hit = 0;

	if (len == 0 || len > img->size || off > img->size - len)
		return 0;
	end = off + len;
	p0 = off >> AM_PAGE_SHIFT;
	p1 = (end - 1) >> AM_PAGE_SHIFT;
	if (p1 >= AM_MAX_PAGES)
		return 0;

	for (p = p0; p <= p1; p++) {
		if (gPages[p] == NULL && !amCacheFill(img, p)) {
			gCacheFallbacks++;
			return 0;
		}
	}

	for (p = p0; p <= p1; p++) {
		unsigned long ps = p << AM_PAGE_SHIFT;
		unsigned long s = (off > ps) ? off : ps;
		unsigned long e = (end < ps + AM_PAGE_SIZE) ? end : ps + AM_PAGE_SIZE;

		CopyMem(gPages[p] + (s - ps), dst + (s - off), e - s);
		hit += e - s;
	}
	gCacheHitBytes += hit;
	return 1;
}

/* Perform one queued read on `ch`. Runs on the loader, or inline on the main
 * task when the loader could not be spawned (synchronous fallback). */
static void
amStreamReadOne(int ch)
{
	struct AmStreamRequest *r = &gReq[ch];
	struct StreamChannel *chan = r->chan;
	int ok = 0;

	if (chan == NULL)
		return;

	r->pending = 0;

	SC_OnStart(chan);

	if (r->img >= 0 && r->img < gNumImages && gImages[r->img].fh != 0 &&
	    r->buf != NULL && r->byteLen > 0) {
		struct AmStreamImage *img = &gImages[r->img];

		if (r->useCache && r->img == 0 &&
		    amCacheRead(img, (UBYTE *)r->buf, r->byteOff, r->byteLen)) {
			ok = 1;
			if (gVerify)
				amVerifyBlock(img, (const UBYTE *)r->buf, r->byteOff, r->byteLen);
		} else if (Seek(img->fh, (LONG)r->byteOff, OFFSET_BEGINNING) != -1) {
			LONG n = Read(img->fh, r->buf, (LONG)r->byteLen);

			if (n == (LONG)r->byteLen)
				ok = 1;
			else
				gCtx.lastIoErr = IoErr();
		} else {
			gCtx.lastIoErr = IoErr();
		}
	} else {
		gCtx.lastIoErr = ERROR_OBJECT_NOT_FOUND;
	}

	if (ok) {
		gCtx.byteCount += r->byteLen;
		gCtx.readCount++;
	} else {
		gCtx.errorCount++;
	}

	SC_OnComplete(chan, ok ? 0 : 1);
}

static void
amStreamLoader(void)
{
	gCtx.loaderTask = FindTask(NULL);
	gCtx.reqSig = AllocSignal(-1);
	if (gCtx.reqSig < 0) {
		/* Cannot receive requests. Tell main and let the Process exit rather
		 * than spin on an invalid signal bit (which would also orphan us). */
		gCtx.loaderExited = 1;
		AM_BARRIER();
		Signal(gCtx.mainTask, 1L << gCtx.mainReadySig);
		return;
	}
	gCtx.loaderExited = 0;

	AM_BARRIER();
	Signal(gCtx.mainTask, 1L << gCtx.mainReadySig);

	for (;;) {
		Wait(1L << gCtx.reqSig);
		AM_BARRIER();

		if (gCtx.quit)
			break;

		/* Drain every channel with a published request (single per channel).
		 * `pending` is set after the payload, so a stale request is never
		 * selected. */
		{
			int ch;
			for (ch = 0; ch < AM_MAX_CHANNELS; ch++) {
				struct StreamChannel *c = gReq[ch].chan;
				if (gReq[ch].pending && c != NULL && SC_IsBusy(c))
					amStreamReadOne(ch);
			}
		}

		AM_BARRIER();
		Signal(gCtx.mainTask, 1L << gCtx.doneSig);
	}

	/* Signal bits are per-task: free our own before the Process exits. The
	 * final Signal(exitSig) is our last action, so main can free its bits as
	 * soon as it observes exitSig (loaderExited is diagnostic only). */
	FreeSignal(gCtx.reqSig);
	gCtx.reqSig = -1;
	gCtx.loaderExited = 1;
	Signal(gCtx.mainTask, 1L << gCtx.exitSig);
}

void
AmStreamInit(void)
{
	struct Process *p;
	LONG loaderPri;
	int i;

	if (gStarted)
		return;

	memset(&gCtx, 0, sizeof(gCtx));
	gCtx.mainReadySig = -1;
	gCtx.reqSig = -1;
	gCtx.doneSig = -1;
	gCtx.exitSig = -1;
	gCtx.mainTask = FindTask(NULL);
	gCtx.mainReadySig = AllocSignal(-1);
	gCtx.doneSig = AllocSignal(-1);
	gCtx.exitSig = AllocSignal(-1);

	gStarted = 1;
	gLoaderUp = 0;
	gNumImages = 0;

	for (i = 0; i < AM_MAX_CHANNELS; i++)
		gReq[i].chan = NULL;
	for (i = 0; i < AM_MAX_IMAGES; i++) {
		gImages[i].fh = 0;
		gImages[i].size = 0;
	}

	if (gCtx.mainReadySig < 0 || gCtx.doneSig < 0 || gCtx.exitSig < 0)
		return;	/* Submit will run inline */

	/* One above whoever started us (the launcher may not be at priority 0); a
	 * Signal() to an equal-priority loader would not run it until the quantum
	 * expires. */
	{
		LONG mainPri = (LONG)gCtx.mainTask->tc_Node.ln_Pri;

		loaderPri = (mainPri >= 126) ? 127 : mainPri + 1;
	}
	p = CreateNewProcTags(
		NP_Entry, (ULONG)amStreamLoader,
		NP_Name, (ULONG)"reVC_cdstream",
		NP_StackSize, AM_LOADER_STACK,
		NP_Priority, loaderPri,	/* above the game task: a Signal() must run the loader at once */
		TAG_DONE);
	if (p == NULL)
		return;	/* Submit will run inline */

	/* Bounded wait for the loader to come up (~5 s at 50 Hz); on failure Submit
	 * runs inline. SetSignal clears the bit as it is read. A loader that
	 * appears only after the timeout stays blocked on reqSig until process
	 * exit (harmless: async silently degrades to sync). */
	{
		int t;
		for (t = 0; t < 250; t++) {
			if (SetSignal(0L, 1L << gCtx.mainReadySig) & (1L << gCtx.mainReadySig))
				break;
			Delay(1);
		}
	}
	AM_BARRIER();
	gLoaderUp = (gCtx.reqSig >= 0) ? 1 : 0;
}

void
AmStreamShutdown(void)
{
	if (!gStarted)
		return;

	if (gLoaderUp) {
		gCtx.quit = 1;
		Signal(gCtx.loaderTask, 1L << gCtx.reqSig);
		/* exitSig is signalled by the loader as its very last action, so it
		 * is safe to free our bits once it arrives (no trailing Signal on a
		 * freed bit, unlike keying off loaderExited). */
		Wait(1L << gCtx.exitSig);
		gLoaderUp = 0;
	}

	/* reqSig was allocated by the loader task and is freed there on exit
	 * (signal bits are per-task); main owns mainReadySig/doneSig/exitSig. */
	if (gCtx.doneSig >= 0)
		FreeSignal(gCtx.doneSig);
	if (gCtx.mainReadySig >= 0)
		FreeSignal(gCtx.mainReadySig);
	if (gCtx.exitSig >= 0)
		FreeSignal(gCtx.exitSig);
	gCtx.reqSig = gCtx.doneSig = gCtx.mainReadySig = gCtx.exitSig = -1;

	gStarted = 0;
}

int
AmStreamIsRunning(void)
{
	return gLoaderUp;
}

int
AmStreamAddImage(const char *path)
{
	char buf[AM_PATH_MAX];
	BPTR fh = 0;
	int variant;

	if (path == NULL || gNumImages >= AM_MAX_IMAGES)
		return -1;

	/* Exact, all-lower, then all-upper, via the shared normalisation helper
	 * (identical to _fcaseopen and the synchronous backend). */
	for (variant = 0; variant < 3; variant++) {
		if (AmigaPathVariant(buf, sizeof(buf), path, variant) == 0 && variant > 0)
			continue;
		fh = Open((STRPTR)buf, MODE_OLDFILE);
		if (fh != 0)
			break;
	}
	if (fh == 0)
		return -1;

	{
		LONG size = -1;

		if (Seek(fh, 0, OFFSET_END) != -1)
			size = Seek(fh, 0, OFFSET_BEGINNING);
		gImages[gNumImages].size = (size > 0) ? (unsigned long)size : 0;
	}

	gImages[gNumImages].fh = fh;

	gNumImages++;
	return gNumImages - 1;
}

void
AmStreamRemoveImages(void)
{
	int i;

	/* Free the cache with the image it mirrors (loader is idle: channels synced). */
	if (gNumImages > 0 && gImages[0].size > 0) {
		unsigned long p;

		for (p = 0; p < AM_MAX_PAGES; p++) {
			if (gPages[p] != NULL) {
				FreeMem(gPageRaw[p], amPageLen(&gImages[0], p) + AM_PAGE_PAD);
				gPageRaw[p] = NULL;
				gPages[p] = NULL;
			}
		}
	}
	{
		int vi;

		for (vi = 0; vi < 3; vi++) {
			if (gVerRaw[vi] != NULL) {
				FreeMem(gVerRaw[vi], AM_VERIFY_CHUNK + AM_PAGE_PAD);
				gVerRaw[vi] = NULL;
			}
		}
		gVerBuf = gVerBuf2 = gVerCache = NULL;
	}
	gCachePages = 0;
	gCacheState = 0;
	gCacheFull = 0;
	gFullMisses = 0;

	for (i = 0; i < gNumImages; i++) {
		if (gImages[i].fh != 0) {
			Close(gImages[i].fh);
			gImages[i].fh = 0;
		}
		gImages[i].size = 0;
	}
	gNumImages = 0;
}

unsigned long
AmStreamImageSize(int img)
{
	if (img < 0 || img >= gNumImages)
		return 0;
	return gImages[img].size;
}

void
AmStreamSubmit(int ch, struct StreamChannel *chan, int img,
               void *buf, unsigned long byteOff, unsigned long byteLen,
               int useCache)
{
	if (ch < 0 || ch >= AM_MAX_CHANNELS)
		return;

	gReq[ch].chan = chan;
	gReq[ch].img = img;
	gReq[ch].buf = buf;
	gReq[ch].byteOff = byteOff;
	gReq[ch].byteLen = byteLen;
	gReq[ch].useCache = useCache;
	gReq[ch].pending = 1;	/* publish last: the loader selects on this */

	if (!gLoaderUp) {
		amStreamReadOne(ch);
		return;
	}

	AM_BARRIER();
	Signal(gCtx.loaderTask, 1L << gCtx.reqSig);
}

void
AmStreamWait(int ch, struct StreamChannel *chan)
{
	(void)ch;

	if (!gLoaderUp)
		return;

	while (SC_IsBusy(chan))
		Wait(1L << gCtx.doneSig);
	AM_BARRIER();
}

void
AmStreamGetStats(unsigned long *reads, unsigned long *errors,
                 unsigned long *bytes)
{
	if (reads)
		*reads = gCtx.readCount;
	if (errors)
		*errors = gCtx.errorCount;
	if (bytes)
		*bytes = gCtx.byteCount;
}

void
AmStreamCacheStats(unsigned long *pages, unsigned long *hitBytes,
                   unsigned long *fillBytes, unsigned long *fallbacks, int *state)
{
	if (pages)
		*pages = gCachePages;
	if (hitBytes)
		*hitBytes = gCacheHitBytes;
	if (fillBytes)
		*fillBytes = gCacheFillBytes;
	if (fallbacks)
		*fallbacks = gCacheFallbacks;
	if (state)
		*state = gCacheFull ? 2 : gCacheState;
}

void
AmStreamVerifyDetail(unsigned long out[6])
{
	int i;

	for (i = 0; i < 6; i++)
		out[i] = gVerDetail[i];
}

void
AmStreamVerifyFill(unsigned long *checked, unsigned long *bad, unsigned long *lastBadOff)
{
	if (checked)
		*checked = gFillChecked;
	if (bad)
		*bad = gFillBad;
	if (lastBadOff)
		*lastBadOff = gFillBadOff;
}

void
AmStreamSetVerify(int on)
{
	gVerify = on;
}

void
AmStreamVerifyStats(unsigned long *checked, unsigned long *mismatches,
                    unsigned long *lastBadOff)
{
	if (checked)
		*checked = gVerChecked;
	if (mismatches)
		*mismatches = gVerMismatch;
	if (lastBadOff)
		*lastBadOff = gVerBadOff;
}

long
AmStreamLastError(void)
{
	return gCtx.lastIoErr;
}

#endif /* AMIGAOS */
