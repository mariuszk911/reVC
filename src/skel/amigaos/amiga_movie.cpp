// AmigaOS intro movie playback; see AmigaMovie.h.
//
//   .mpg --read hook--> mpegv.library --pictures--> MpvToRGB -> texture -> quad
//                            |
//                            +--packet hook--> byte queue --> mpega.library
//                                              --> AHI stream bus (the clock)
//
// The audio output position is the master clock: a picture is shown when the
// sound has reached its time stamp, dropped when it is late, and B pictures are
// not even decoded while the video lags far behind. Without sound the system
// timer is the clock.
//
// Everything runs on the main task. Waiting and decoding both keep the audio
// serviced; the mixer's lead (250 ms) covers the longest single picture.

#include "common.h"

#include "main.h"		// DoRWStuffStartOfFrame, Scene, SCREEN_WIDTH/HEIGHT
#include "Sprite2d.h"		// CSprite2d
#include "Frontend.h"		// FrontEndMenuManager.m_PrefsLanguage
#include "platform.h"		// psCameraShowRaster
#include "amiga_boot.h"		// amiga_boot_log/ms/us/poll_events/...
#include "SplashScreen.h"	// splash::FitCentred
#ifdef RW_OGLES2
#include "ogles2/rwogles2host.h"
#else
#include "mini/rwminihost.h"	// rwminiGetFrameStats (device texture cap)
#endif
#include "Timer.h"		// CTimer::Initialise
#include "main.h"
#include "AmigaMovie.h"
#include "AmigaMovieAudio.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// AmigaOS headers last: their macros collide with game identifiers.
#ifdef DeleteFile
#undef DeleteFile
#endif
#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <utility/hooks.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/mpegv.h>

struct Library *MpegvBase = NULL;

namespace {

// One formatted line in reVC.log (debug() only reaches the console).
void
Log(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	int n = snprintf(line, sizeof(line), "[boot] ");
	va_start(ap, fmt);
	vsnprintf(line + n, sizeof(line) - n, fmt, ap);
	va_end(ap);
	n = (int)strlen(line);
	if(n > 0 && line[n - 1] == '\n')
		line[n - 1] = 0;	// amiga_boot_log ends the line itself
	amiga_boot_log(line);
}

const uint32 kReadSize = 64 * 1024;
const uint32 kCacheLine = 64;
// Give up looking for sound after this much of the file without any.
const uint32 kAudioProbeBytes = 2 * 1024 * 1024;
const uint32 kSeekAheadLimit = 256 * 1024;
const uint32 kMaxQueueBytes = 1024 * 1024;	// sound waiting for mpega
const int32 kMaxOffsetMs = 2000;		// sane audio/video start difference

const int32 kEarlyMs = 5;		// show a picture this much ahead of its time
const int32 kLateDropMs = 40;		// one picture at 25 fps
const int32 kSkipBOnMs = 120;
const int32 kSkipBOffMs = 20;
const uint32 kMaxFrozenMs = 200;	// show a late picture rather than freeze
const uint32 kAudioStallMs = 500;	// no clock progress: fall back to timer
const uint32 kSkipArmMs = 300;		// ignore presses carried into a movie

struct Movie
{
	BPTR file;
	uint32 fileSize;
	uint32 fileRead;
	uint8 *readBase;		// as allocated
	uint8 *readBuf;			// cache-line aligned inside readBase

	APTR mpv;
	struct Hook readHook;
	struct Hook packetHook;

	// Audio elementary stream: bytes [base, base + len) are held.
	uint8 *queue;
	uint32 queueCap, queueLen, queueBase, queuePos;
	bool keepAll;			// while mpega probes and may seek back
	bool muted;			// nobody will read the sound: drop it
	bool half;			// decoding at half size
	uint32 audioStream;		// 0xC0..0xDF, 0 until the first packet
	bool haveAudioPts;
	uint32 audioPts;		// of the first audio packet
	AmigaMovieAudioSource source;
};

// ---- video bytes: file -> mpegv ------------------------------------------

// Read() goes into our own buffer, never into mpegv's: on PiStorm the DMA
// driver corrupts the tail of a destination that shares its last cache line
// with other data, and the library's buffer alignment is unknown.
ULONG
ReadFunc(register struct Hook *hook __asm("a0"),
         register APTR mpv __asm("a2"),
         register struct MpvRead *req __asm("a1"))
{
	Movie *m = (Movie *)hook->h_Data;
	uint32 want = (uint32)req->mr_Length;
	LONG got;

	(void)mpv;
	if(want > kReadSize)
		want = kReadSize;
	got = Read(m->file, m->readBuf, (LONG)want);
	if(got <= 0)
		return (ULONG)got;	// 0 end, -1 error
	memcpy(req->mr_Buffer, m->readBuf, (size_t)got);
	m->fileRead += (uint32)got;
	return (ULONG)got;
}

// ---- audio bytes: mpegv's packet hook -> queue -> mpega -------------------

ULONG
PacketFunc(register struct Hook *hook __asm("a0"),
           register APTR mpv __asm("a2"),
           register struct MpvPacket *pkt __asm("a1"))
{
	Movie *m = (Movie *)hook->h_Data;

	(void)mpv;
	if(m->muted || pkt->mp_Stream < 0xC0 || pkt->mp_Stream > 0xDF)
		return 0;
	if(m->audioStream == 0)
		m->audioStream = pkt->mp_Stream;
	if(pkt->mp_Stream != m->audioStream)
		return 0;
	if(!m->haveAudioPts && (pkt->mp_Flags & MPVPF_PTS)){
		m->audioPts = pkt->mp_PTS;
		m->haveAudioPts = true;
	}

	// Drop what mpega has consumed.
	if(!m->keepAll && m->queuePos - m->queueBase >= kReadSize){
		uint32 used = m->queuePos - m->queueBase;
		memmove(m->queue, m->queue + used, m->queueLen - used);
		m->queueLen -= used;
		m->queueBase += used;
	}
	if(m->queueLen - (m->queuePos - m->queueBase) > kMaxQueueBytes)
		return 0;	// mpega is not keeping up; drop rather than grow
	if(m->queueLen + pkt->mp_Length > m->queueCap){
		uint32 cap = m->queueCap ? m->queueCap : 2 * kReadSize;
		while(cap < m->queueLen + pkt->mp_Length)
			cap *= 2;
		uint8 *p = (uint8 *)realloc(m->queue, cap);
		if(p == NULL)
			return 0;	// a gap in the sound, nothing worse
		m->queue = p;
		m->queueCap = cap;
	}
	memcpy(m->queue + m->queueLen, pkt->mp_Data, pkt->mp_Length);
	m->queueLen += pkt->mp_Length;
	return 0;
}

// Demultiplex one more packet; mpegv keeps the video for MpvDecode.
bool
Pump(Movie *m)
{
	if(m->audioStream == 0 && m->fileRead > kAudioProbeBytes)
		return false;
	return MpvPump(m->mpv) != 0;
}

unsigned
AudioRead(void *user, void *buf, unsigned bytes)
{
	Movie *m = (Movie *)user;
	uint8 *dst = (uint8 *)buf;
	uint32 done = 0;

	while(done < bytes){
		uint32 avail = m->queueBase + m->queueLen - m->queuePos;
		if(avail == 0){
			if(!Pump(m))
				break;
			continue;
		}
		if(avail > bytes - done)
			avail = bytes - done;
		memcpy(dst + done, m->queue + (m->queuePos - m->queueBase), avail);
		m->queuePos += avail;
		done += avail;
	}
	return done;
}

int
AudioSeek(void *user, unsigned pos)
{
	Movie *m = (Movie *)user;

	if(pos < m->queueBase)
		return 1;
	if(pos > m->queueBase + m->queueLen + kSeekAheadLimit)
		return 1;
	while(pos > m->queueBase + m->queueLen)
		if(!Pump(m))
			return 1;
	m->queuePos = pos;
	return 0;
}

// ---- open / close ----------------------------------------------------------

void
MovieClose(Movie *m)
{
	if(m->mpv)
		MpvClose(m->mpv);
	if(m->file)
		Close(m->file);
	if(m->readBase)
		FreeMem(m->readBase, kReadSize + 2 * kCacheLine);
	free(m->queue);
}

bool
MovieOpen(Movie *m, const char *path, bool half)
{
	memset(m, 0, sizeof(*m));
	m->file = Open((STRPTR)path, MODE_OLDFILE);
	if(!m->file){
		Log("movie: no '%s'\n", path);
		return false;
	}
	Seek(m->file, 0, OFFSET_END);
	LONG size = Seek(m->file, 0, OFFSET_BEGINNING);
	m->fileSize = size > 0 ? (uint32)size : 0;

	// The buffer owns every cache line it touches (see ReadFunc).
	m->readBase = (uint8 *)AllocMem(kReadSize + 2 * kCacheLine, MEMF_PUBLIC);
	if(m->readBase == NULL){
		MovieClose(m);
		return false;
	}
	m->readBuf = (uint8 *)(((uint32)m->readBase + kCacheLine - 1) & ~(kCacheLine - 1));

	m->readHook.h_Entry = (ULONG (*)())ReadFunc;
	m->readHook.h_Data = m;
	m->packetHook.h_Entry = (ULONG (*)())PacketFunc;
	m->packetHook.h_Data = m;
	m->keepAll = true;

	bool canHalf = MpegvBase->lib_Version > 2 ||
	               (MpegvBase->lib_Version == 2 && MpegvBase->lib_Revision >= 6);
	m->half = half && canHalf;
	struct TagItem tags[] = {
		{ MPVA_ReadHook, (ULONG)&m->readHook },
		{ MPVA_PacketHook, (ULONG)&m->packetHook },
		{ canHalf ? MPVA_Half : TAG_IGNORE, (ULONG)(half ? TRUE : FALSE) },
		{ TAG_DONE, 0 }
	};
	m->mpv = MpvOpen(tags);
	if(m->mpv == NULL){
		Log("movie: MpvOpen failed for '%s'\n", path);
		MovieClose(m);
		return false;
	}
	return true;
}

// ---- drawing ---------------------------------------------------------------

// Restores on scope exit every render state the player changes.
class RenderStateGuard
{
public:
	RenderStateGuard(void)
	{
		for(int i = 0; i < kCount; i++)
			RwRenderStateGet(State(i), &mValues[i]);
		mAlphaTestFunc = rw::GetRenderState(rw::ALPHATESTFUNC);
	}
	~RenderStateGuard(void)
	{
		for(int i = 0; i < kCount; i++)
			RwRenderStateSet(State(i), mValues[i]);
		rw::SetRenderState(rw::ALPHATESTFUNC, mAlphaTestFunc);
	}

private:
	static const int kCount = 6;
	static RwRenderState State(int i)
	{
		static const RwRenderState states[kCount] = {
			rwRENDERSTATETEXTURERASTER, rwRENDERSTATETEXTUREADDRESS,
			rwRENDERSTATETEXTUREFILTER, rwRENDERSTATEZTESTENABLE,
			rwRENDERSTATEZWRITEENABLE, rwRENDERSTATEVERTEXALPHAENABLE
		};
		return states[i];
	}

	void *mValues[kCount];
	uint32 mAlphaTestFunc;
};

// Texture side for a picture side. The PiStorm3D minigl.library lays texture
// rows out for power-of-two widths: a 640 or 320 wide RGBA upload comes out
// sheared and striped. MiniGL therefore gets the next power of two and the
// picture fills its top-left corner. ogles2 (GLES2) takes any size.
static int
TextureSide(int side)
{
#ifdef RW_OGLES2
	return side;
#else
	int s = 1;
	while(s < side)
		s <<= 1;
	return s;
#endif
}

class Screen
{
public:
	Screen(void) : mTexture(nil), mWidth(0), mHeight(0), mU(1.0f), mV(1.0f) {}
	~Screen(void) { if(mTexture) RwTextureDestroy(mTexture); }

	bool Upload(struct MpvPicture *pic)
	{
		if((pic->mpic_Width != mWidth || pic->mpic_Height != mHeight) &&
		   !Create(pic->mpic_Width, pic->mpic_Height))
			return false;
		RwRaster *raster = RwTextureGetRaster(mTexture);
		uint8 *pixels = (uint8 *)RwRasterLock(raster, 0, rwRASTERLOCKWRITE);
		if(pixels == nil)
			return false;
		// Byte order R, G, B, A on both render backends.
		MpvToRGB(pic, pixels, raster->stride, MPVR_RGBA32);
		RwRasterUnlock(raster);
		return true;
	}

	void Draw(float aspectW, float aspectH)
	{
		if(!DoRWStuffStartOfFrame(0, 0, 0, 0, 0, 0, 255))
			return;
		{
			RenderStateGuard guard;
			RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, (void*)rwTEXTUREADDRESSCLAMP);
			RwRenderStateSet(rwRENDERSTATETEXTUREFILTER, (void*)rwFILTERLINEAR);
			RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)FALSE);
			RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
			RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)FALSE);
			rw::SetRenderState(rw::ALPHATESTFUNC, rw::ALPHAALWAYS);

			splash::Rect r = splash::FitCentred(aspectW, aspectH,
			                                    SCREEN_WIDTH, SCREEN_HEIGHT, 0.0f);
			CRGBA white(255, 255, 255, 255);
			// mU/mV crop a padded texture to the picture (1 when unpadded).
			CSprite2d::SetVertices(CRect(r.x, r.y, r.x + r.w, r.y + r.h),
			                       white, white, white, white,
			                       0.0f, 0.0f, mU, 0.0f, 0.0f, mV, mU, mV);
			RwRenderStateSet(rwRENDERSTATETEXTURERASTER, RwTextureGetRaster(mTexture));
			RwIm2DRenderPrimitive(rwPRIMTYPETRIFAN, CSprite2d::GetVertices(), 4);
		}
		RwCameraEndUpdate(Scene.camera);
		psCameraShowRaster(Scene.camera);
	}

private:
	bool Create(int width, int height)
	{
		if(mTexture){
			RwTextureDestroy(mTexture);
			mTexture = nil;
		}
		mWidth = mHeight = 0;
		int texW = TextureSide(width);
		int texH = TextureSide(height);
		RwRaster *raster = RwRasterCreate(texW, texH, 32,
		                                  rwRASTERTYPETEXTURE | rwRASTERFORMAT8888);
		if(raster == nil)
			return false;
		mTexture = RwTextureCreate(raster);
		if(mTexture == nil){
			RwRasterDestroy(raster);
			return false;
		}
		mWidth = width;
		mHeight = height;
		// Each lock hands out a fresh, uninitialised buffer, so the padding
		// holds garbage: stop half a texel short of it so linear filtering at
		// the right and bottom edges does not blend it in.
		mU = texW > width ? (width - 0.5f) / texW : 1.0f;
		mV = texH > height ? (height - 0.5f) / texH : 1.0f;
		return true;
	}

	RwTexture *mTexture;
	int mWidth, mHeight;
	float mU, mV;
};

// ---- clock -----------------------------------------------------------------

// Position in the movie, in ms from the start of the sound (or of the video
// when there is none). Never runs backwards.
class Clock
{
public:
	void Start(bool audio, int32 at)
	{
		mAudio = audio;
		mNow = audio ? 0 : at;
		mLastPlayed = 0;
		mLastChange = amiga_boot_ms();
		mOrigin = mLastChange - (uint32)mNow;
	}

	int32 Now(void)
	{
		uint32 ms = amiga_boot_ms();
		if(mAudio){
			uint32 played = amigaMovieAudioPlayedMs();
			if(played != mLastPlayed){
				mLastPlayed = played;
				mLastChange = ms;
			}
			if((int32)played > mNow)
				mNow = (int32)played;
			if(amigaMovieAudioFinished() || ms - mLastChange > kAudioStallMs){
				Log("movie: sound %s at %ld ms, timing by the system timer",
				    amigaMovieAudioFinished() ? "ended" : "stalled", (long)mNow);
				mAudio = false;		// the video may outlast the sound
				mOrigin = ms - (uint32)mNow;
			}
		}else
			mNow = (int32)(ms - mOrigin);
		return mNow;
	}

private:
	bool mAudio;
	int32 mNow;
	uint32 mLastPlayed, mLastChange, mOrigin;
};

// ---- playback --------------------------------------------------------------

// False once the movie should stop: skipped, or the game is quitting.
bool
Tick(bool audio, uint32 startMs)
{
	if(audio)
		amigaMovieAudioService();
	amiga_boot_poll_events();
	if(amiga_boot_should_quit())
		return false;
	return !(amiga_boot_skip_pressed() && amiga_boot_ms() - startMs > kSkipArmMs);
}

void
PlayMovie(const char *path, bool half)
{
	static Movie movie;		// the hooks and mpega keep pointers into it
	Movie *m = &movie;
	struct MpvInfo info;

	if(!MovieOpen(m, path, half))
		return;
	if(!MpvGetInfo(m->mpv, &info)){
		Log("movie: '%s' is not an MPEG video\n", path);
		MovieClose(m);
		return;
	}

	m->source.user = m;
	m->source.read = AudioRead;
	m->source.seek = AudioSeek;
	m->source.size = m->fileSize;
	bool audio = amigaMovieAudioOpen(&m->source);
	m->keepAll = false;
	m->muted = !audio;

	Log("movie: '%s' %ux%u period=%lu/90000 s audio=%d half=%d\n",
	      path, (unsigned)info.mi_Width, (unsigned)info.mi_Height,
	      (unsigned long)info.mi_Period, (int)audio, (int)m->half);

	{
		Screen screen;
		Clock clock;
		LONG error = MPVE_OK;
		bool skipB = false;
		bool started = false;
		int32 offsetMs = 0;
		uint32 shown = 0, dropped = 0;
		uint32 decodeUs = 0, uploadUs = 0, decoded = 0;
		uint32 startMs = amiga_boot_ms();
		uint32 lastShownMs = startMs;

		amiga_boot_skip_pressed();	// forget earlier presses

		while(Tick(audio, startMs)){
			uint32 t0 = amiga_boot_us();
			struct MpvPicture *pic = MpvDecode(m->mpv, &error);
			decodeUs += amiga_boot_us() - t0;
			if(pic == NULL){
				if(error == MPVE_MORE)
					continue;
				break;
			}
			decoded++;

			if(!started){
				// Sound's time 0 is its first time stamp; place the video
				// against it.
				if(audio && m->haveAudioPts && (pic->mpic_Flags & MPVPF_PTS)){
					int32 off = (int32)(pic->mpic_PTS - pic->mpic_Time - m->audioPts) / 90;
					if(off > -kMaxOffsetMs && off < kMaxOffsetMs)
						offsetMs = off;
					else
						Log("movie: ignoring start offset %ld ms", (long)off);
				}
				clock.Start(audio, offsetMs + (int32)(pic->mpic_Time / 90));
				lastShownMs = amiga_boot_ms();
				started = true;
			}

			int32 due = offsetMs + (int32)(pic->mpic_Time / 90);
			int32 late = clock.Now() - due;
			if(!m->muted && amigaMovieAudioFinished())
				m->muted = true;	// nobody reads the rest of the sound

			if(!skipB && late > kSkipBOnMs){
				skipB = true;
				MpvControl(m->mpv, MPVC_SKIPB, TRUE);
			}else if(skipB && late < kSkipBOffMs){
				skipB = false;
				MpvControl(m->mpv, MPVC_SKIPB, FALSE);
			}

			if(late > kLateDropMs && amiga_boot_ms() - lastShownMs < kMaxFrozenMs){
				dropped++;
				continue;
			}

			bool stop = false;
			int32 wait;
			while((wait = due - kEarlyMs - clock.Now()) > 0){
				if(!Tick(audio, startMs)){
					stop = true;
					break;
				}
				if(wait > 25)
					amiga_boot_yield();
			}
			if(stop)
				break;

			t0 = amiga_boot_us();
			if(!screen.Upload(pic)){
				Log("movie: cannot upload %ux%u\n",
				      (unsigned)pic->mpic_Width, (unsigned)pic->mpic_Height);
				break;
			}
			screen.Draw((float)info.mi_ShownWidth, (float)info.mi_Height);
			uploadUs += amiga_boot_us() - t0;
			lastShownMs = amiga_boot_ms();
			shown++;
		}

		// Let the tail of the sound out.
		if(error == MPVE_END && audio){
			uint32 end = amiga_boot_ms();
			while(!amigaMovieAudioFinished() && amiga_boot_ms() - end < 1000 &&
			      Tick(audio, startMs))
				amiga_boot_yield();
		}

		Log("movie: done in %lu ms: shown=%lu dropped=%lu skippedB=%lu "
		      "decode=%lu us/pic upload+draw=%lu us/pic end=%ld\n",
		      (unsigned long)(amiga_boot_ms() - startMs),
		      (unsigned long)shown, (unsigned long)dropped,
		      (unsigned long)MpvControl(m->mpv, MPVC_SKIPPEDB, 0),
		      (unsigned long)(decoded ? decodeUs / decoded : 0),
		      (unsigned long)(shown ? uploadUs / shown : 0), (long)error);
	}

	if(audio)
		amigaMovieAudioClose();		// before the queue it reads goes
	MovieClose(m);
}

} // namespace

void
AmigaPlayIntroMovies(bool half)
{
	MpegvBase = OpenLibrary((STRPTR)MPEGVNAME, MPEGVVERSION);
	if(MpegvBase == NULL){
		amiga_boot_log("[boot] movie: no mpegv.library 2+, skipping intros");
		return;
	}

	{
#ifdef RW_OGLES2
		RwOgles2Stats stats;
		rwogles2GetFrameStats(&stats);
#else
		RwMiniStats stats;
		rwminiGetFrameStats(&stats);
#endif
		// A 640 wide picture does not fit (its texture is wider still when
		// padded to a power of two): take the half size one.
		if(stats.maxTextureSize > 0 && (int)stats.maxTextureSize < TextureSide(640))
			half = true;
	}

	PlayMovie("movies/Logo.mpg", half);

	if(!amiga_boot_should_quit()){
		const char *titles = "movies/GTAtitles.mpg";
		if(FrontEndMenuManager.m_PrefsLanguage == CMenuManager::LANGUAGE_GERMAN ||
		   FrontEndMenuManager.m_PrefsLanguage == CMenuManager::LANGUAGE_FRENCH){
			BPTR lock = Lock((STRPTR)"movies/GTAtitlesGER.mpg", ACCESS_READ);
			if(lock){
				UnLock(lock);
				titles = "movies/GTAtitlesGER.mpg";
			}
		}
		PlayMovie(titles, half);
	}

	CloseLibrary(MpegvBase);
	MpegvBase = NULL;
	CTimer::Initialise();	// the game clock stood still meanwhile
}
