#ifndef __GTA_AMIGA_MOVIE_AUDIO_H__
#define __GTA_AMIGA_MOVIE_AUDIO_H__

/*
 * A movie's MPEG audio track played through the AHI stream bus
 * (sampman_ahi.cpp). The caller owns the bytes: they are pulled through the
 * callbacks from inside amigaMovieAudioOpen() and amigaMovieAudioService().
 * AmigaOS only; one movie at a time.
 */

struct AmigaMovieAudioSource
{
	void *user;
	/* Up to `bytes` of the elementary audio stream; 0 at the end. */
	unsigned (*read)(void *user, void *buf, unsigned bytes);
	/* Absolute byte position; 0 on success, non-zero if no longer held. */
	int (*seek)(void *user, unsigned pos);
	unsigned size;		/* upper bound for the stream length in bytes */
};

/* False if there is no AHI output or no mpega.library, or it rejects the data.
 * `src` must stay valid until amigaMovieAudioClose(). */
bool amigaMovieAudioOpen(const AmigaMovieAudioSource *src);
/* Decode and mix ahead; call at least every ~100 ms. */
void amigaMovieAudioService(void);
/* Milliseconds of the track that have actually reached the output. */
unsigned amigaMovieAudioPlayedMs(void);
/* True once the whole track has been mixed out. */
bool amigaMovieAudioFinished(void);
void amigaMovieAudioClose(void);

#endif // __GTA_AMIGA_MOVIE_AUDIO_H__
