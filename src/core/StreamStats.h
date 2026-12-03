#ifndef __GTA_STREAMSTATS_H__
#define __GTA_STREAMSTATS_H__

/*
 * REVC_STREAMSTATS: opt-in streaming diagnostics (AmigaOS only).
 *
 * The engine's streaming path is shared with upstream reVC and is only
 * instrumented here; every hook is a no-op unless the switch is set. The
 * implementation lives in src/core/StreamStats.cpp and logs through
 * amiga_boot_log() (not debug(), which is off unless REVC_DEBUGLOG is set).
 *
 * What it answers, per window and per slow frame:
 *   - request rate and maximum requested-list size
 *   - files/bytes parsed vs. bytes actually read from disk (waste ratio)
 *   - ConvertBufferToObject / FinishLoadingLargeFile CPU and slowest files
 *   - MakeSpaceFor evictions and collision/scene LoadAllRequestedModels cost
 *   - top loaded/removed resources (eviction thrash)
 *   - main-task milliseconds blocked in CdStreamSync (I/O wait)
 *   - request-to-loaded latency histograms (dff all / dff in front of the
 *     camera / txd) and the slowest ids (Phase 0 of the latency plan)
 *   - per batch: read time (issue -> first poll that finds it done, so an
 *     upper bound by up to one frame) vs. convert time, and why it ended
 *   - GetNextFileOnCd walks: entries visited and TXD/anim dependency skips
 *   - new requests split in front of / behind the camera
 *
 * Switches (see FUN_WITH_FLAGS.md):
 *   REVC_STREAMSTATS=1            enable (default off)
 *   REVC_STREAMSTATS_FRAMES=N     dump a window every N CStreaming::Update
 *                                 calls (default 150)
 *   REVC_STREAMSTATS_SLOW_MS=N    log a slow frame when the streaming update
 *                                 takes at least N ms; at most 8 lines per
 *                                 window, the rest are counted and summarised
 *                                 (default 20, 0 = off)
 */

#ifdef AMIGAOS

/* Batch end reasons for ssBatchIssued. */
enum {
	SS_END_NOMORE,		/* no further adjacent requested file */
	SS_END_DEP,		/* next model's TXD/anim is not loaded */
	SS_END_COMBO,		/* second ped, or vehicle/big file combination */
	SS_END_PRIO,		/* next file is not a priority request */
	SS_END_BUFFER,		/* channel buffer would overflow */
	SS_END_SLOTS,		/* all channel slots used */
	SS_END_NUM
};

int  ssEnabled(void);
void ssFrameBegin(void);
void ssFrameEnd(void);

/*
 * Automatic in-run A/B. While REVC_STREAMSTATS is on, the run is cut into
 * ~SS_AB_SEGMENT_S second segments that alternate between arm 0 (baseline) and
 * arm 1 (variant), the order inside each pair randomised. Code under test asks
 * ssAbArm() and takes the variant path when it returns 1; with stats off it is
 * always 0. All metrics are attributed per arm and compared in the window dump,
 * so one play session answers the A/B question (open-world runs can't be
 * repeated). With nothing wired to the arm, B vs A is an A/A noise check.
 */
int  ssAbArm(void);

void ssRequestAdded(int streamId);
void ssRequestFront(int streamId, int inFront);
void ssListSize(int n);
void ssBatchIssued(int ch, int files, unsigned int bytes, int endReason);
void ssBatchReady(int ch);
void ssBatchConverted(int ch);
void ssPickWalk(int visited, int depSkips);
void ssConvertDone(int streamId, unsigned int ms);
void ssFinishDone(int streamId, unsigned int ms);
void ssResourceLoaded(int streamId, unsigned int bytes);
void ssResourceRemoved(int streamId);

unsigned int ssMakeSpaceBegin(void);
void ssMakeSpaceDone(unsigned int t0, int evicted, int fallback);

unsigned int ssLoadAllBegin(void);
void ssLoadAllDone(unsigned int t0, int files, unsigned int bytes);

void ssShutdown(void);

/* Help key marker: log a snapshot of the streamer plus a census of the entities
 * around the camera (loaded / queued / not requested / no RW object), so a
 * pop-in you see can be tied to the exact state. Works without
 * REVC_STREAMSTATS: nothing runs or is logged until the key is pressed, so it
 * does not disturb timing. */
void ssMarker(void);

#else /* !AMIGAOS */

inline int ssEnabled(void) { return 0; }
inline void ssFrameBegin(void) {}
inline void ssFrameEnd(void) {}

inline int ssAbArm(void) { return 0; }
inline void ssRequestAdded(int) {}
inline void ssRequestFront(int, int) {}
inline void ssListSize(int) {}
inline void ssBatchIssued(int, int, unsigned int, int) {}
inline void ssBatchReady(int) {}
inline void ssBatchConverted(int) {}
inline void ssPickWalk(int, int) {}
inline void ssConvertDone(int, unsigned int) {}
inline void ssFinishDone(int, unsigned int) {}
inline void ssResourceLoaded(int, unsigned int) {}
inline void ssResourceRemoved(int) {}

inline unsigned int ssMakeSpaceBegin(void) { return 0; }
inline void ssMakeSpaceDone(unsigned int, int, int) {}

inline unsigned int ssLoadAllBegin(void) { return 0; }
inline void ssLoadAllDone(unsigned int, int, unsigned int) {}

inline void ssShutdown(void) {}
inline void ssMarker(void) {}

#endif /* AMIGAOS */

#endif /* __GTA_STREAMSTATS_H__ */
