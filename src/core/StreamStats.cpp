/*
 * StreamStats.cpp - REVC_STREAMSTATS streaming diagnostics (AmigaOS only).
 *
 * The engine streaming code is upstream reVC; all calls into this module are
 * behind #ifdef AMIGAOS in Streaming.cpp and are no-ops when the switch is off.
 * While enabled, hooks only do integer adds and a timestamp at the frame
 * boundary; the window dump (every REVC_STREAMSTATS_FRAMES updates) and the
 * slow-frame line are the only log writes.
 *
 * Logging uses amiga_boot_log(), not debug(): debug() is compiled in but
 * disabled unless REVC_DEBUGLOG is set, and the stats must not require that
 * switch.
 */
#if defined(AMIGAOS)

#include "common.h"

#include "StreamStats.h"
#include "Platform.h"
#include "Streaming.h"
#include "ModelInfo.h"
#include "TxdStore.h"
#include "ColStore.h"
#include "AnimManager.h"
#include "amiga_boot.h"
#include "AmigaStreamAsync.h"
#include "Camera.h"
#include "World.h"
#include "Entity.h"
#include "Renderer.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SS_TOP		8
#define SS_SLOW_LOG_MAX	8
#define SS_MB		(1024u * 1024u)

struct SsTop
{
	int id[SS_TOP];
	unsigned int val[SS_TOP];
};

static int ssOn;
static int ssInited;

static unsigned int ssDumpFrames;
static unsigned int ssSlowMs;

static SsTop ssTopLoad;
static SsTop ssTopRemove;
static SsTop ssTopSlow;

/* Per-window per-resource counters (reset at each dump). NULL while off. */
static uint16 *ssWinLoad;
static uint16 *ssWinRemove;

/* Frame timer (ssFrameBegin/End bracket CStreaming::Update). */
static unsigned int ssFrameT0;
static unsigned int ssFrameSeq;

/* Current frame counters. */
static unsigned int ssCurReq;
static unsigned int ssCurList;
static unsigned int ssCurFiles;
static unsigned int ssCurBytes;
static unsigned int ssCurBatches;
static unsigned int ssCurBatchFiles;
static unsigned int ssCurConvMs;
static unsigned int ssCurFinMs;
static unsigned int ssCurMakeSpaceMs;
static unsigned int ssCurEvicts;
static unsigned int ssCurEvictFallback;
static unsigned int ssCurLoadAllCalls;
static unsigned int ssCurLoadAllFiles;
static unsigned int ssCurLoadAllBytes;
static unsigned int ssCurLoadAllMs;

/* Window counters. */
static unsigned int ssWinFrames;
static unsigned int ssWinStreamUs;
static unsigned int ssWinStreamMaxUs;
static unsigned int ssWinListMax;
static unsigned int ssWinReq;
static unsigned int ssWinFiles;
static unsigned int ssWinBytes;
static unsigned int ssWinBatches;
static unsigned int ssWinBatchFiles;
static unsigned int ssWinBatchBytes;
static unsigned int ssWinConvMs;
static unsigned int ssWinFinMs;
/* Conversion/finish CPU split by resource type (the slow-frame decision). */
static unsigned int ssWinConvDff, ssWinConvTxd, ssWinConvCol, ssWinConvAnim;
static unsigned int ssWinFilesDff, ssWinFilesTxd, ssWinFilesCol, ssWinFilesAnim;
static unsigned int ssWinMakeSpaceMs;
static unsigned int ssWinEvicts;
static unsigned int ssWinEvictFallback;
static unsigned int ssWinLoadAllCalls;
static unsigned int ssWinLoadAllFiles;
static unsigned int ssWinLoadAllBytes;
static unsigned int ssWinLoadAllMs;

/* Cumulative totals (shutdown line). */
static unsigned int ssTotFiles;
static unsigned int ssTotBytes;
static unsigned int ssTotBatches;
static unsigned int ssTotEvicts;
static unsigned int ssTotConvMs;
static unsigned int ssTotFinMs;
static unsigned int ssTotLoadAllMs;

/* Phase 0: request-to-loaded latency. Stamp is amiga_boot_us()|1 (0 = none). */
#define SS_LAT_BUCKETS	8
static const unsigned int ssLatLimMs[SS_LAT_BUCKETS-1] = {50, 100, 250, 500, 1000, 2000, 5000};
static unsigned int *ssReqStamp;
static uint8 *ssReqFront;
static unsigned int ssLatHist[3][SS_LAT_BUCKETS];	/* dff, dff in front, txd */
static unsigned int ssLatSumMs[3], ssLatN[3];
static SsTop ssTopLat;

/* In-run A/B: cumulative per-arm accumulators (never reset by a window). */
#define SS_AB_SEGMENT_US	(45u * 1000u * 1000u)
struct SsArmAcc
{
	unsigned int segs, us;
	unsigned int frames, frameUs, frameMaxUs, slowFrames;
	unsigned int lat[2][SS_LAT_BUCKETS];	/* dff in front, txd */
	unsigned int latSumMs[2], latN[2];
	unsigned int ioN, ioSumMs, cvN, cvSumMs;
	unsigned int batches, batchFiles;
	unsigned int walks, walkVisited;
};
static SsArmAcc ssArmAcc[2];
static int ssArmCur;
static unsigned int ssArmSegT0;
static int ssArmPairIdx;		/* 0: first of pair, 1: second */
static int ssArmFirst;			/* arm that opens the current pair */
static unsigned int ssArmRng = 2463534242u;
static int ssChArm[2];
static unsigned int ssWinReqFront, ssWinReqBehind;

/* Per-batch read vs convert. Channels are 0/1. */
static unsigned int ssChIssueUs[2];
static unsigned int ssChReadyUs[2];
static int ssChEnd[2];
static unsigned int ssBatchIoN, ssBatchIoSumMs, ssBatchIoMaxMs;
static unsigned int ssBatchCvN, ssBatchCvSumMs, ssBatchCvMaxMs;
static unsigned int ssBatchFilesHist[4];	/* 1, 2-3, 4-7, 8+ */
static unsigned int ssBatchEnd[SS_END_NUM];
static unsigned int ssWinWalks, ssWinWalkVisited, ssWinWalkDepSkips, ssWinWalkMax;

/* Last CdStreamGetStats sample, for the per-window disk deltas. */
static unsigned long ssLastReads;
static unsigned long ssLastReadBytes;
static unsigned long ssLastErrors;
/* Cumulative CdStreamSync block time at the last window. */
static unsigned int ssLastBlockMs;
/* Slow-frame log budget for the current window. */
static unsigned int ssSlowLogged;
static unsigned int ssSlowSuppressed;

static void
ssLog(const char *fmt, ...)
{
	char buf[400];
	va_list va;

	va_start(va, fmt);
	vsnprintf(buf, sizeof(buf), fmt, va);
	va_end(va);
	amiga_boot_log(buf);
}

static void
ssName(int id, char *buf, int n)
{
	buf[0] = '\0';
	if(id < 0 || id >= NUMSTREAMINFO)
		return;

	if(id < STREAM_OFFSET_TXD){
		CBaseModelInfo *mi = CModelInfo::GetModelInfo(id);
		if(mi)
			snprintf(buf, n, "%s.dff", mi->GetModelName());
	}else if(id < STREAM_OFFSET_COL){
		int slot = id - STREAM_OFFSET_TXD;
		TxdDef *def = CTxdStore::GetSlot(slot);
		if(def)
			snprintf(buf, n, "%s.txd", def->name);
	}else if(id < STREAM_OFFSET_ANIM){
		int slot = id - STREAM_OFFSET_COL;
		ColDef *def = CColStore::GetSlot(slot);
		if(def)
			snprintf(buf, n, "%s.col", def->name);
	}else{
		CAnimBlock *blk = CAnimManager::GetAnimationBlock(id - STREAM_OFFSET_ANIM);
		if(blk)
			snprintf(buf, n, "%s.ifp", blk->name);
	}
}

static void
ssTopClear(SsTop *t)
{
	int i;
	for(i = 0; i < SS_TOP; i++){
		t->id[i] = -1;
		t->val[i] = 0;
	}
}

static void
ssTopBubble(SsTop *t, int i)
{
	while(i > 0 && t->val[i] > t->val[i-1]){
		int id = t->id[i];
		unsigned int v = t->val[i];
		t->id[i] = t->id[i-1];
		t->val[i] = t->val[i-1];
		t->id[i-1] = id;
		t->val[i-1] = v;
		i--;
	}
}

/* Update/insert a unique id entry (load/remove counters). */
static void
ssTopSet(SsTop *t, int id, unsigned int v)
{
	int i;

	if(id < 0)
		return;
	for(i = 0; i < SS_TOP; i++)
		if(t->id[i] == id){
			t->val[i] = v;
			ssTopBubble(t, i);
			return;
		}
	for(i = 0; i < SS_TOP; i++)
		if(t->id[i] < 0){
			t->id[i] = id;
			t->val[i] = v;
			ssTopBubble(t, i);
			return;
		}
	if(v > t->val[SS_TOP-1]){
		t->id[SS_TOP-1] = id;
		t->val[SS_TOP-1] = v;
		ssTopBubble(t, SS_TOP-1);
	}
}

/* Insert a standalone sample (slow-file list allows duplicates). */
static void
ssTopAdd(SsTop *t, int id, unsigned int v)
{
	int i;

	for(i = 0; i < SS_TOP; i++)
		if(t->id[i] < 0){
			t->id[i] = id;
			t->val[i] = v;
			ssTopBubble(t, i);
			return;
		}
	if(v > t->val[SS_TOP-1]){
		t->id[SS_TOP-1] = id;
		t->val[SS_TOP-1] = v;
		ssTopBubble(t, SS_TOP-1);
	}
}

static void
ssDumpTop(const char *tag, const SsTop *t)
{
	char line[400];
	char name[40];
	char piece[80];
	int i, off;

	off = snprintf(line, sizeof(line), "streamstats top %s:", tag);
	if(off < 0)
		off = 0;
	for(i = 0; i < SS_TOP && t->id[i] >= 0; i++){
		ssName(t->id[i], name, sizeof(name));
		snprintf(piece, sizeof(piece), " '%s' %u", name, t->val[i]);
		if(off + (int)strlen(piece) >= (int)sizeof(line) - 1)
			break;
		strcpy(line + off, piece);
		off += (int)strlen(piece);
	}
	ssLog("%s", line);
}

static unsigned int
ssArmRand(void)
{
	ssArmRng ^= ssArmRng << 13;
	ssArmRng ^= ssArmRng >> 17;
	ssArmRng ^= ssArmRng << 5;
	return ssArmRng;
}

/* Called at each frame end: close the segment when its time is up. */
static void
ssArmTick(unsigned int now)
{
	if((unsigned int)(now - ssArmSegT0) < SS_AB_SEGMENT_US)
		return;
	ssArmAcc[ssArmCur].us += now - ssArmSegT0;
	ssArmAcc[ssArmCur].segs++;
	ssArmSegT0 = now;
	if(ssArmPairIdx == 0){
		ssArmCur = 1 - ssArmFirst;
		ssArmPairIdx = 1;
	}else{
		ssArmFirst = (int)(ssArmRand() & 1);
		ssArmCur = ssArmFirst;
		ssArmPairIdx = 0;
	}
}

/* Upper bound (ms) of the bucket holding the p-th percentile; 0 if no data. */
static unsigned int
ssPct(const unsigned int *h, unsigned int n, unsigned int pct)
{
	unsigned int need = (n * pct + 99) / 100, acc = 0;
	int b;

	if(n == 0)
		return 0;
	for(b = 0; b < SS_LAT_BUCKETS; b++){
		acc += h[b];
		if(acc >= need)
			return b < SS_LAT_BUCKETS-1 ? ssLatLimMs[b] : 9999;
	}
	return 9999;
}

static void
ssDumpAb(void)
{
	int a;

	for(a = 0; a < 2; a++){
		const SsArmAcc *x = &ssArmAcc[a];
		unsigned int fr = x->frames ? x->frames : 1;

		ssLog("streamstats AB arm%d: segs=%u t=%us frame avg=%ums max=%ums slow=%u "
		      "| front-dff n=%u avg=%ums p50<%ums p90<%ums p99<%ums "
		      "| txd n=%u avg=%ums p90<%ums",
		      a, x->segs, x->us / 1000000u, x->frameUs / (fr * 1000), (x->frameMaxUs + 500) / 1000,
		      x->slowFrames,
		      x->latN[0], x->latN[0] ? x->latSumMs[0] / x->latN[0] : 0,
		      ssPct(x->lat[0], x->latN[0], 50), ssPct(x->lat[0], x->latN[0], 90),
		      ssPct(x->lat[0], x->latN[0], 99),
		      x->latN[1], x->latN[1] ? x->latSumMs[1] / x->latN[1] : 0,
		      ssPct(x->lat[1], x->latN[1], 90));
		ssLog("streamstats AB arm%d: io avg=%ums/%u cv avg=%ums/%u batch files avg=%u.%u "
		      "pick visited avg=%u",
		      a, x->ioN ? x->ioSumMs / x->ioN : 0, x->ioN,
		      x->cvN ? x->cvSumMs / x->cvN : 0, x->cvN,
		      x->batches ? x->batchFiles / x->batches : 0,
		      x->batches ? (x->batchFiles * 10 / x->batches) % 10 : 0,
		      x->walks ? x->walkVisited / x->walks : 0);
	}
}

static void
ssDumpCache(void)
{
	unsigned long pages, hit, fill, fb;
	int st;

	AmStreamCacheStats(&pages, &hit, &fill, &fb, &st);
	ssLog("streamstats AB imgcache: state=%d pages=%lu (%luMB) hit=%luMB fill=%luMB "
	      "fallbacks=%lu", st, pages, (pages * 128ul) / 1024ul, hit / SS_MB,
	      fill / SS_MB, fb);
}

static void
ssResetFrame(void)
{
	ssCurReq = 0;
	ssCurList = 0;
	ssCurFiles = 0;
	ssCurBytes = 0;
	ssCurBatches = 0;
	ssCurBatchFiles = 0;
	ssCurConvMs = 0;
	ssCurFinMs = 0;
	ssCurMakeSpaceMs = 0;
	ssCurEvicts = 0;
	ssCurEvictFallback = 0;
	ssCurLoadAllCalls = 0;
	ssCurLoadAllFiles = 0;
	ssCurLoadAllBytes = 0;
	ssCurLoadAllMs = 0;
}

static void
ssResetWindow(void)
{
	ssWinFrames = 0;
	ssWinStreamUs = 0;
	ssWinStreamMaxUs = 0;
	ssWinListMax = 0;
	ssWinReq = 0;
	ssWinFiles = 0;
	ssWinBytes = 0;
	ssWinBatches = 0;
	ssWinBatchFiles = 0;
	ssWinBatchBytes = 0;
	ssWinConvMs = 0;
	ssWinFinMs = 0;
	ssWinConvDff = 0;
	ssWinConvTxd = 0;
	ssWinConvCol = 0;
	ssWinConvAnim = 0;
	ssWinFilesDff = 0;
	ssWinFilesTxd = 0;
	ssWinFilesCol = 0;
	ssWinFilesAnim = 0;
	ssWinMakeSpaceMs = 0;
	ssWinEvicts = 0;
	ssWinEvictFallback = 0;
	ssWinLoadAllCalls = 0;
	ssWinLoadAllFiles = 0;
	ssWinLoadAllBytes = 0;
	ssWinLoadAllMs = 0;
	ssSlowLogged = 0;
	ssSlowSuppressed = 0;

	if(ssWinLoad)
		memset(ssWinLoad, 0, NUMSTREAMINFO * sizeof(uint16));
	if(ssWinRemove)
		memset(ssWinRemove, 0, NUMSTREAMINFO * sizeof(uint16));

	ssTopClear(&ssTopLoad);
	ssTopClear(&ssTopRemove);
	ssTopClear(&ssTopSlow);
	ssTopClear(&ssTopLat);

	memset(ssLatHist, 0, sizeof(ssLatHist));
	memset(ssLatSumMs, 0, sizeof(ssLatSumMs));
	memset(ssLatN, 0, sizeof(ssLatN));
	memset(ssBatchFilesHist, 0, sizeof(ssBatchFilesHist));
	memset(ssBatchEnd, 0, sizeof(ssBatchEnd));
	ssWinReqFront = ssWinReqBehind = 0;
	ssBatchIoN = ssBatchIoSumMs = ssBatchIoMaxMs = 0;
	ssBatchCvN = ssBatchCvSumMs = ssBatchCvMaxMs = 0;
	ssWinWalks = ssWinWalkVisited = ssWinWalkDepSkips = ssWinWalkMax = 0;
}

static unsigned int
ssUsedMB(void)
{
	return (unsigned int)(CStreaming::ms_memoryUsed / SS_MB);
}

static void
ssTypeConvAdd(int streamId, unsigned int ms, int countFile)
{
	if(streamId < 0)
		return;
	if(streamId < STREAM_OFFSET_TXD){
		ssWinConvDff += ms;
		if(countFile)
			ssWinFilesDff++;
	}else if(streamId < STREAM_OFFSET_COL){
		ssWinConvTxd += ms;
		if(countFile)
			ssWinFilesTxd++;
	}else if(streamId < STREAM_OFFSET_ANIM){
		ssWinConvCol += ms;
		if(countFile)
			ssWinFilesCol++;
	}else{
		ssWinConvAnim += ms;
		if(countFile)
			ssWinFilesAnim++;
	}
}

static void
ssLogSlow(unsigned int us)
{
	ssLog("streamstats slow: frame=%u ms=%u req=%u list=%u files=%u bytes=%u "
	      "batches=%u bfiles=%u conv=%ums fin=%ums evict=%u fallback=%u "
	      "makespace=%ums loadall=%u/%ufiles/%ubytes/%ums mem=%u/%uMB",
	      ssFrameSeq, (us + 500) / 1000, ssCurReq, ssCurList,
	      ssCurFiles, ssCurBytes,
	      ssCurBatches, ssCurBatchFiles, ssCurConvMs, ssCurFinMs,
	      ssCurEvicts, ssCurEvictFallback,
	      ssCurMakeSpaceMs, ssCurLoadAllCalls,
	      ssCurLoadAllFiles, ssCurLoadAllBytes, ssCurLoadAllMs,
	      ssUsedMB(), (unsigned int)(CStreaming::ms_memoryAvailable / SS_MB));
}

static void
ssDumpWindow(void)
{
	unsigned int frames;
	unsigned long reads, errors, readBytes;
	unsigned long dReads, dBytes, dErrors;
	unsigned int blockMs, blockTotal;
	unsigned long ratio;

	CdStreamGetStats(&reads, &errors, &readBytes);
	dReads = reads - ssLastReads;
	dBytes = readBytes - ssLastReadBytes;
	dErrors = errors - ssLastErrors;
	ssLastReads = reads;
	ssLastReadBytes = readBytes;
	ssLastErrors = errors;

	/* Cumulative; keep the delta for the window and leave the shutdown
	 * diagnostic (CdStreamShutdown's mainBlockMs) intact. */
	blockTotal = AmStreamBlockMs();
	blockMs = blockTotal - ssLastBlockMs;
	ssLastBlockMs = blockTotal;

	frames = ssWinFrames ? ssWinFrames : 1;

	ssLog("streamstats: frames=%u stream avg=%u max=%u ms listmax=%u req=%u",
	      ssWinFrames, ssWinStreamUs / (frames * 1000),
	      (ssWinStreamMaxUs + 500) / 1000, ssWinListMax, ssWinReq);
	ssLog("streamstats: files=%u bytes=%u batches=%u bfiles=%u "
	      "bbytes=%u conv=%ums fin=%ums",
	      ssWinFiles, ssWinBytes, ssWinBatches, ssWinBatchFiles,
	      ssWinBatchBytes, ssWinConvMs, ssWinFinMs);
	ssLog("streamstats: conv type dff=%ums/%u txd=%ums/%u col=%ums/%u "
	      "anim=%ums/%u",
	      ssWinConvDff, ssWinFilesDff, ssWinConvTxd, ssWinFilesTxd,
	      ssWinConvCol, ssWinFilesCol, ssWinConvAnim, ssWinFilesAnim);
	ssLog("streamstats: evict=%u fallback=%u makespace=%ums "
	      "loadall=%u/%ufiles/%ubytes/%ums",
	      ssWinEvicts, ssWinEvictFallback, ssWinMakeSpaceMs,
	      ssWinLoadAllCalls, ssWinLoadAllFiles, ssWinLoadAllBytes,
	      ssWinLoadAllMs);
	ratio = ssWinBytes ? (unsigned long)((dBytes * 100ul) / ssWinBytes) : 0;
	ssLog("streamstats: disk reads=%lu bytes=%lu err=%lu block=%ums "
	      "read/load=%lu%%",
	      dReads, dBytes, dErrors, blockMs, ratio);
	ssLog("streamstats: mem used=%uMB avail=%uMB",
	      ssUsedMB(), (unsigned int)(CStreaming::ms_memoryAvailable / SS_MB));

	ssLog("streamstats: newreq front=%u behind=%u", ssWinReqFront, ssWinReqBehind);
	{
		static const char *nm[3] = {"dff", "dff-front", "txd"};
		int k;
		for(k = 0; k < 3; k++)
			ssLog("streamstats: latency %s n=%u avg=%ums  <50=%u <100=%u <250=%u "
			      "<500=%u <1s=%u <2s=%u <5s=%u >=5s=%u", nm[k], ssLatN[k],
			      ssLatN[k] ? ssLatSumMs[k] / ssLatN[k] : 0,
			      ssLatHist[k][0], ssLatHist[k][1], ssLatHist[k][2],
			      ssLatHist[k][3], ssLatHist[k][4], ssLatHist[k][5],
			      ssLatHist[k][6], ssLatHist[k][7]);
	}
	ssDumpTop("latms", &ssTopLat);
	ssLog("streamstats: batch io n=%u avg=%ums max=%ums | convert n=%u avg=%ums max=%ums",
	      ssBatchIoN, ssBatchIoN ? ssBatchIoSumMs / ssBatchIoN : 0, ssBatchIoMaxMs,
	      ssBatchCvN, ssBatchCvN ? ssBatchCvSumMs / ssBatchCvN : 0, ssBatchCvMaxMs);
	ssLog("streamstats: batch files 1=%u 2-3=%u 4-7=%u 8+=%u | end nomore=%u dep=%u "
	      "combo=%u prio=%u buffer=%u slots=%u",
	      ssBatchFilesHist[0], ssBatchFilesHist[1], ssBatchFilesHist[2],
	      ssBatchFilesHist[3], ssBatchEnd[SS_END_NOMORE], ssBatchEnd[SS_END_DEP],
	      ssBatchEnd[SS_END_COMBO], ssBatchEnd[SS_END_PRIO], ssBatchEnd[SS_END_BUFFER],
	      ssBatchEnd[SS_END_SLOTS]);
	ssLog("streamstats: pick walks=%u visited avg=%u max=%u depskips=%u",
	      ssWinWalks, ssWinWalks ? ssWinWalkVisited / ssWinWalks : 0,
	      ssWinWalkMax, ssWinWalkDepSkips);

	ssDumpTop("load", &ssTopLoad);
	ssDumpTop("rm", &ssTopRemove);
	ssDumpTop("slowms", &ssTopSlow);

	if(ssSlowSuppressed)
		ssLog("streamstats: %u slow frames suppressed (cap %u/window)",
		      ssSlowSuppressed, SS_SLOW_LOG_MAX);

	ssResetWindow();
}

static void
ssInit(void)
{
	ssInited = 1;
	if(!amiga_boot_streamstats())
		return;

	ssDumpFrames = (unsigned int)amiga_boot_streamstats_frames();
	if(ssDumpFrames < 1)
		ssDumpFrames = 1;
	ssSlowMs = (unsigned int)amiga_boot_streamstats_slow_ms();

	ssWinLoad = (uint16 *)calloc(NUMSTREAMINFO, sizeof(uint16));
	ssWinRemove = (uint16 *)calloc(NUMSTREAMINFO, sizeof(uint16));
	if(ssWinLoad == nil || ssWinRemove == nil){
		if(ssWinLoad)
			free(ssWinLoad);
		if(ssWinRemove)
			free(ssWinRemove);
		ssWinLoad = nil;
		ssWinRemove = nil;
		ssLog("streamstats: disabled, cannot allocate %u bytes",
		      (unsigned int)(2 * NUMSTREAMINFO * sizeof(uint16)));
		return;
	}

	ssReqStamp = (unsigned int *)calloc(NUMSTREAMINFO, sizeof(unsigned int));
	ssReqFront = (uint8 *)calloc(NUMSTREAMINFO, 1);
	if(ssReqStamp == nil || ssReqFront == nil){
		free(ssReqStamp);
		free(ssReqFront);
		ssReqStamp = nil;
		ssReqFront = nil;
		ssLog("streamstats: latency tracking off, out of memory");
	}

	ssArmRng ^= amiga_boot_us() | 1;
	ssArmFirst = (int)(ssArmRand() & 1);
	ssArmCur = ssArmFirst;
	ssArmPairIdx = 0;
	ssArmSegT0 = amiga_boot_us();
	memset(ssArmAcc, 0, sizeof(ssArmAcc));

	ssOn = 1;
	ssFrameSeq = 0;
	ssResetFrame();
	ssResetWindow();
	ssLastReads = 0;
	ssLastReadBytes = 0;
	ssLastErrors = 0;
	ssLastBlockMs = 0;

	ssLog("streamstats: on frames=%u slow=%ums async=%d",
	      ssDumpFrames, ssSlowMs, AmStreamIsRunning());
}

int
ssEnabled(void)
{
	if(!ssInited)
		ssInit();
	return ssOn;
}

void
ssFrameBegin(void)
{
	if(!ssEnabled())
		return;
	ssFrameT0 = amiga_boot_us();
}

void
ssFrameEnd(void)
{
	unsigned int us;

	if(!ssOn)
		return;

	us = amiga_boot_us() - ssFrameT0;
	{
		SsArmAcc *x = &ssArmAcc[ssArmCur];
		x->frames++;
		x->frameUs += us;
		if(us > x->frameMaxUs)
			x->frameMaxUs = us;
		if(ssSlowMs && us >= ssSlowMs * 1000)
			x->slowFrames++;
		ssArmTick(amiga_boot_us());
	}
	ssFrameSeq++;
	ssWinFrames++;
	ssWinStreamUs += us;
	if(us > ssWinStreamMaxUs)
		ssWinStreamMaxUs = us;

	if(ssSlowMs && us >= ssSlowMs * 1000){
		if(ssSlowLogged < SS_SLOW_LOG_MAX){
			ssSlowLogged++;
			ssLogSlow(us);
		}else
			ssSlowSuppressed++;
	}

	ssResetFrame();

	if(ssWinFrames >= ssDumpFrames){
		ssDumpWindow();
		ssDumpAb();
		ssDumpCache();
	}
}

int
ssAbArm(void)
{
	return ssEnabled() ? ssArmCur : 0;
}

void
ssRequestAdded(int streamId)
{
	if(!ssEnabled())
		return;
	ssCurReq++;
	ssWinReq++;
	if(ssReqStamp && streamId >= 0 && streamId < NUMSTREAMINFO){
		ssReqStamp[streamId] = amiga_boot_us() | 1;
		ssReqFront[streamId] = (uint8)(ssArmCur << 1);
	}
}

void
ssRequestFront(int streamId, int inFront)
{
	if(!ssOn)
		return;
	if(inFront)
		ssWinReqFront++;
	else
		ssWinReqBehind++;
	if(ssReqFront && streamId >= 0 && streamId < NUMSTREAMINFO)
		ssReqFront[streamId] = (uint8)((ssReqFront[streamId] & 2) | (inFront ? 1 : 0));
}

static void
ssLatencyDone(int streamId)
{
	unsigned int ms;
	int k, b;

	if(!ssReqStamp || streamId < 0 || streamId >= NUMSTREAMINFO ||
	   ssReqStamp[streamId] == 0)
		return;
	ms = (amiga_boot_us() - ssReqStamp[streamId]) / 1000;
	ssReqStamp[streamId] = 0;

	if(streamId < STREAM_OFFSET_TXD)
		k = 0;
	else if(streamId < STREAM_OFFSET_COL)
		k = 2;
	else
		return;

	for(b = 0; b < SS_LAT_BUCKETS-1 && ms >= ssLatLimMs[b]; b++)
		;
	{
		SsArmAcc *x = &ssArmAcc[(ssReqFront[streamId] >> 1) & 1];
		int kk = k == 2 ? 1 : (ssReqFront[streamId] & 1) ? 0 : -1;
		if(kk >= 0){
			x->lat[kk][b]++;
			x->latSumMs[kk] += ms;
			x->latN[kk]++;
		}
	}
	ssLatHist[k][b]++;
	ssLatSumMs[k] += ms;
	ssLatN[k]++;
	if(k == 0 && (ssReqFront[streamId] & 1)){
		ssLatHist[1][b]++;
		ssLatSumMs[1] += ms;
		ssLatN[1]++;
	}
	ssTopAdd(&ssTopLat, streamId, ms);
}

void
ssListSize(int n)
{
	if(!ssEnabled())
		return;
	if(n < 0)
		n = 0;
	ssCurList = (unsigned int)n;
	if(ssCurList > ssWinListMax)
		ssWinListMax = ssCurList;
}

void
ssBatchIssued(int ch, int files, unsigned int bytes, int endReason)
{
	if(!ssEnabled())
		return;
	if(ch >= 0 && ch < 2){
		ssChIssueUs[ch] = amiga_boot_us() | 1;
		ssChReadyUs[ch] = 0;
	}
	if(ch >= 0 && ch < 2)
		ssChArm[ch] = ssArmCur;
	ssArmAcc[ssArmCur].batches++;
	ssArmAcc[ssArmCur].batchFiles += (unsigned int)files;
	ssBatchFilesHist[files <= 1 ? 0 : files <= 3 ? 1 : files <= 7 ? 2 : 3]++;
	if(endReason >= 0 && endReason < SS_END_NUM)
		ssBatchEnd[endReason]++;
	ssCurBatches++;
	ssCurBatchFiles += (unsigned int)files;
	ssWinBatches++;
	ssWinBatchFiles += (unsigned int)files;
	ssWinBatchBytes += bytes;
	ssTotBatches++;
}

void
ssBatchReady(int ch)
{
	unsigned int ms;

	if(!ssOn || ch < 0 || ch > 1 || ssChIssueUs[ch] == 0)
		return;
	ssChReadyUs[ch] = amiga_boot_us() | 1;
	ms = (ssChReadyUs[ch] - ssChIssueUs[ch]) / 1000;
	ssChIssueUs[ch] = 0;
	ssArmAcc[ssChArm[ch]].ioN++;
	ssArmAcc[ssChArm[ch]].ioSumMs += ms;
	ssBatchIoN++;
	ssBatchIoSumMs += ms;
	if(ms > ssBatchIoMaxMs)
		ssBatchIoMaxMs = ms;
}

void
ssBatchConverted(int ch)
{
	unsigned int ms;

	if(!ssOn || ch < 0 || ch > 1 || ssChReadyUs[ch] == 0)
		return;
	ms = (amiga_boot_us() - ssChReadyUs[ch]) / 1000;
	ssChReadyUs[ch] = 0;
	ssArmAcc[ssChArm[ch]].cvN++;
	ssArmAcc[ssChArm[ch]].cvSumMs += ms;
	ssBatchCvN++;
	ssBatchCvSumMs += ms;
	if(ms > ssBatchCvMaxMs)
		ssBatchCvMaxMs = ms;
}

void
ssPickWalk(int visited, int depSkips)
{
	if(!ssEnabled())
		return;
	ssArmAcc[ssArmCur].walks++;
	ssArmAcc[ssArmCur].walkVisited += (unsigned int)visited;
	ssWinWalks++;
	ssWinWalkVisited += (unsigned int)visited;
	ssWinWalkDepSkips += (unsigned int)depSkips;
	if((unsigned int)visited > ssWinWalkMax)
		ssWinWalkMax = (unsigned int)visited;
}

void
ssConvertDone(int streamId, unsigned int ms)
{
	if(!ssEnabled())
		return;
	ssLatencyDone(streamId);
	ssCurFiles++;
	ssCurConvMs += ms;
	ssWinFiles++;
	ssWinConvMs += ms;
	ssTotFiles++;
	ssTotConvMs += ms;
	ssTypeConvAdd(streamId, ms, 1);
	if(ms >= 2)
		ssTopAdd(&ssTopSlow, streamId, ms);
}

void
ssFinishDone(int streamId, unsigned int ms)
{
	if(!ssEnabled())
		return;
	ssLatencyDone(streamId);
	ssCurFinMs += ms;
	ssWinFinMs += ms;
	ssTotFinMs += ms;
	ssTypeConvAdd(streamId, ms, 0);
	if(ms >= 2)
		ssTopAdd(&ssTopSlow, streamId, ms);
}

void
ssResourceLoaded(int streamId, unsigned int bytes)
{
	if(!ssEnabled())
		return;
	ssCurBytes += bytes;
	ssWinBytes += bytes;
	ssTotBytes += bytes;

	if(ssWinLoad && streamId >= 0 && streamId < NUMSTREAMINFO){
		if(ssWinLoad[streamId] != 0xFFFF)
			ssWinLoad[streamId]++;
		ssTopSet(&ssTopLoad, streamId, ssWinLoad[streamId]);
	}
}

void
ssResourceRemoved(int streamId)
{
	if(!ssEnabled())
		return;

	if(ssWinRemove && streamId >= 0 && streamId < NUMSTREAMINFO){
		if(ssWinRemove[streamId] != 0xFFFF)
			ssWinRemove[streamId]++;
		ssTopSet(&ssTopRemove, streamId, ssWinRemove[streamId]);
	}
}

unsigned int
ssMakeSpaceBegin(void)
{
	if(!ssEnabled())
		return 0;
	return amiga_boot_us() | 1;
}

void
ssMakeSpaceDone(unsigned int t0, int evicted, int fallback)
{
	unsigned int ms;

	if(!ssOn || t0 == 0)
		return;

	ms = (amiga_boot_us() - t0) / 1000;
	ssCurMakeSpaceMs += ms;
	ssWinMakeSpaceMs += ms;
	ssCurEvicts += (unsigned int)evicted;
	ssWinEvicts += (unsigned int)evicted;
	ssTotEvicts += (unsigned int)evicted;
	if(fallback){
		ssCurEvictFallback++;
		ssWinEvictFallback++;
	}
}

unsigned int
ssLoadAllBegin(void)
{
	if(!ssEnabled())
		return 0;
	ssCurLoadAllCalls++;
	ssWinLoadAllCalls++;
	return amiga_boot_us() | 1;
}

void
ssLoadAllDone(unsigned int t0, int files, unsigned int bytes)
{
	unsigned int ms;

	if(!ssOn || t0 == 0)
		return;

	ms = (amiga_boot_us() - t0) / 1000;
	ssCurLoadAllFiles += (unsigned int)files;
	ssCurLoadAllBytes += bytes;
	ssCurLoadAllMs += ms;
	ssWinLoadAllFiles += (unsigned int)files;
	ssWinLoadAllBytes += bytes;
	ssWinLoadAllMs += ms;
	ssTotLoadAllMs += ms;
}

#define SS_MARK_DIST		80.0f
#define SS_MARK_SAMPLES		8

struct SsCensus
{
	unsigned int ents, notLoaded, queued, reading, loaded, loadedNoRw;
	unsigned int notRequestable;	/* dontStream / invisible / hidden area flags */
	/* Nearest entities (any distance within +-3 sectors) whose model is not
	 * loaded, so a request that is skipped by the origin-distance test shows. */
	int nearId[SS_MARK_SAMPLES];
	float nearDist[SS_MARK_SAMPLES];
	float nearLod[SS_MARK_SAMPLES];
	unsigned char nearState[SS_MARK_SAMPLES];
	unsigned char nearInReq[SS_MARK_SAMPLES];
	int nNear;
	float camX, camY;
};

static void
ssCensusList(CPtrList &list, int all, float x, float y, float xmin, float ymin,
             float xmax, float ymax, SsCensus *c)
{
	CPtrNode *node;

	for(node = list.first; node; node = node->next){
		CEntity *e = (CEntity *)node->item;
		CBaseModelInfo *mi;
		CStreamingInfo *si;
		int id, inReq;
		float lod, lodSq, dist;
		CVector2D pos(0.0f, 0.0f);

		if(e->m_scanCode == CWorld::GetCurrentScanCode())
			continue;
		e->m_scanCode = CWorld::GetCurrentScanCode();

		id = e->GetModelIndex();
		mi = CModelInfo::GetModelInfo(id);
		if(mi == nil)
			continue;

		pos = CVector2D(e->GetPosition());
		/* Only building model infos (simple/time) carry LOD distances. */
		lod = mi->IsBuilding() ? ((CSimpleModelInfo *)mi)->GetLargestLodDistance() : 0.0f;
		lodSq = lod * lod;
		if(lodSq > SS_MARK_DIST * SS_MARK_DIST)
			lodSq = SS_MARK_DIST * SS_MARK_DIST;
		dist = (CVector2D(x, y) - pos).Magnitude();
		/* Same test as CStreaming::ProcessEntitiesInSectorList. */
		inReq = all || (xmin < pos.x && pos.x < xmax && ymin < pos.y && pos.y < ymax &&
		                dist * dist < lodSq);

		si = &CStreaming::ms_aInfoForModel[id];
		if(si->m_loadState == STREAMSTATE_NOTLOADED || si->m_loadState == STREAMSTATE_INQUEUE){
			/* keep the nearest few, one slot per model id */
			int i, k = -1;
			for(i = 0; i < c->nNear; i++)
				if(c->nearId[i] == id){
					k = i;
					break;
				}
			if(k >= 0){
				if(dist >= c->nearDist[k])
					goto counted;
			}else if(c->nNear < SS_MARK_SAMPLES)
				k = c->nNear++;
			else{
				int far = 0;
				for(i = 1; i < c->nNear; i++)
					if(c->nearDist[i] > c->nearDist[far])
						far = i;
				if(dist >= c->nearDist[far])
					goto counted;
				k = far;
			}
			c->nearId[k] = id;
			c->nearDist[k] = dist;
			c->nearLod[k] = lod;
			c->nearState[k] = si->m_loadState;
			c->nearInReq[k] = inReq ? 1 : 0;
		}
counted:
		if(!inReq)
			continue;

		c->ents++;
		if(e->bStreamingDontDelete || e->bDontStream || !e->bIsVisible)
			c->notRequestable++;

		switch(si->m_loadState){
		case STREAMSTATE_LOADED:
			c->loaded++;
			if(e->m_rwObject == nil)
				c->loadedNoRw++;
			break;
		case STREAMSTATE_INQUEUE:
			c->queued++;
			break;
		case STREAMSTATE_NOTLOADED:
			c->notLoaded++;
			break;
		default:
			c->reading++;
			break;
		}
	}
}

void
ssMarker(void)
{
	static unsigned int seq;
	SsCensus c;
	CStreamingInfo *si;
	char line[400], name[40], piece[80];
	int off, n, ix, iy, i;
	int ixmin, ixmax, iymin, iymax;
	const CVector &cp = TheCamera.GetPosition();
	float xmin = cp.x - SS_MARK_DIST, xmax = cp.x + SS_MARK_DIST;
	float ymin = cp.y - SS_MARK_DIST, ymax = cp.y + SS_MARK_DIST;

	memset(&c, 0, sizeof(c));
	ixmin = CWorld::GetSectorIndexX(xmin);
	if(ixmin < 0) ixmin = 0;
	ixmax = CWorld::GetSectorIndexX(xmax);
	if(ixmax >= NUMSECTORS_X) ixmax = NUMSECTORS_X-1;
	iymin = CWorld::GetSectorIndexY(ymin);
	if(iymin < 0) iymin = 0;
	iymax = CWorld::GetSectorIndexY(ymax);
	if(iymax >= NUMSECTORS_Y) iymax = NUMSECTORS_Y-1;

	/* Same sector walk and distance test as CStreaming::AddModelsToRequestList. */
	CWorld::AdvanceCurrentScanCode();
	for(iy = iymin; iy <= iymax; iy++){
		int dy = iy - CWorld::GetSectorIndexY(cp.y);
		for(ix = ixmin; ix <= ixmax; ix++){
			int dx = ix - CWorld::GetSectorIndexX(cp.x);
			int d = dx*dx + dy*dy;
			CSector *sect = CWorld::GetSector(ix, iy);

			if(d > 3*3)
				continue;
			ssCensusList(sect->m_lists[ENTITYLIST_BUILDINGS], d <= 0, cp.x, cp.y, xmin, ymin, xmax, ymax, &c);
			ssCensusList(sect->m_lists[ENTITYLIST_BUILDINGS_OVERLAP], d <= 0, cp.x, cp.y, xmin, ymin, xmax, ymax, &c);
			ssCensusList(sect->m_lists[ENTITYLIST_OBJECTS], d <= 0, cp.x, cp.y, xmin, ymin, xmax, ymax, &c);
			ssCensusList(sect->m_lists[ENTITYLIST_DUMMIES], d <= 0, cp.x, cp.y, xmin, ymin, xmax, ymax, &c);
		}
	}

	seq++;
	ssLog("streamstats MARK #%u frame=%u arm=%d cam=%d,%d,%d | camz<55=%d disable=%d loadingPrio=%d",
	      seq, ssFrameSeq, ssArmCur, (int)cp.x, (int)cp.y, (int)cp.z,
	      cp.z < 55.0f, CStreaming::ms_disableStreaming, CRenderer::m_loadingPriority);
	ssLog("streamstats MARK #%u streamer: requested=%d prio=%d ch0=%d ch1=%d bigmodel=%d "
	      "err=%d mem=%u/%uMB", seq, (int)CStreaming::ms_numModelsRequested,
	      (int)CStreaming::ms_numPriorityRequests, (int)CStreaming::ms_channel[0].state,
	      (int)CStreaming::ms_channel[1].state, CStreaming::ms_bLoadingBigModel,
	      (int)CStreaming::ms_channelError, ssUsedMB(),
	      (unsigned int)(CStreaming::ms_memoryAvailable / SS_MB));
	ssLog("streamstats MARK #%u census (entities near camera): total=%u loaded=%u "
	      "loaded-no-rwobject=%u queued=%u reading=%u NOT-LOADED=%u (of which dontstream/invisible=%u)",
	      seq, c.ents, c.loaded, c.loadedNoRw, c.queued, c.reading, c.notLoaded,
	      c.notRequestable);

	/* nearest not-loaded / queued entities, nearest first: name dist/lod state req */
	{
		int order[SS_MARK_SAMPLES], j, t;

		for(i = 0; i < c.nNear; i++)
			order[i] = i;
		for(i = 1; i < c.nNear; i++)
			for(j = i; j > 0 && c.nearDist[order[j]] < c.nearDist[order[j-1]]; j--){
				t = order[j]; order[j] = order[j-1]; order[j-1] = t;
			}
		off = snprintf(line, sizeof(line),
		               "streamstats MARK #%u nearest unloaded (dist/lod, Q=queued, r=in request range):", seq);
		for(i = 0; i < c.nNear; i++){
			int k = order[i];
			ssName(c.nearId[k], name, sizeof(name));
			snprintf(piece, sizeof(piece), " '%s' %d/%d%s%s", name, (int)c.nearDist[k],
			         (int)c.nearLod[k], c.nearState[k] == STREAMSTATE_INQUEUE ? "Q" : "",
			         c.nearInReq[k] ? "r" : "");
			if(off + (int)strlen(piece) >= (int)sizeof(line) - 1)
				break;
			strcpy(line + off, piece);
			off += (int)strlen(piece);
		}
		ssLog("%s", line);
	}

	plat::RendererSnapshot(line, sizeof(line));
	if(line[0])
		ssLog("streamstats MARK #%u renderer: %s", seq, line);

	off = snprintf(line, sizeof(line), "streamstats MARK #%u requested list head:", seq);
	n = 0;
	for(si = CStreaming::ms_startRequestedList.m_next;
	    si != &CStreaming::ms_endRequestedList && n < SS_MARK_SAMPLES; si = si->m_next, n++){
		ssName((int)(si - CStreaming::ms_aInfoForModel), name, sizeof(name));
		snprintf(piece, sizeof(piece), " '%s'%s", name, si->IsPriority() ? "!" : "");
		if(off + (int)strlen(piece) >= (int)sizeof(line) - 1)
			break;
		strcpy(line + off, piece);
		off += (int)strlen(piece);
	}
	ssLog("%s", line);
}

void
ssShutdown(void)
{
	if(!ssInited)
		return;

	/*
	 * Do not call ssDumpWindow() here: CGame::ShutDown() calls
	 * CModelInfo::ShutDown() and CAnimManager::Shutdown() before
	 * CStreaming::Shutdown(), so the top-list name resolution would walk dead
	 * pools. The periodic in-game dumps already carry the names; at exit only
	 * numeric totals and the streaming memory are safe to print.
	 */
	if(ssOn){
		ssLog("streamstats: total frames=%u files=%u bytes=%u batches=%u "
		      "evicts=%u conv=%ums fin=%ums loadall=%ums",
		      ssFrameSeq, ssTotFiles, ssTotBytes, ssTotBatches,
		      ssTotEvicts, ssTotConvMs, ssTotFinMs, ssTotLoadAllMs);
		ssDumpAb();
		ssDumpCache();
		ssLog("streamstats: shutdown mem used=%uMB avail=%uMB",
		      ssUsedMB(),
		      (unsigned int)(CStreaming::ms_memoryAvailable / SS_MB));
	}

	if(ssWinLoad)
		free(ssWinLoad);
	if(ssWinRemove)
		free(ssWinRemove);
	free(ssReqStamp);
	free(ssReqFront);
	ssReqStamp = nil;
	ssReqFront = nil;
	ssWinLoad = nil;
	ssWinRemove = nil;
	ssOn = 0;
	ssInited = 0;
}

#endif /* AMIGAOS */
