#ifndef __GTA_AMIGA_MOVIE_H__
#define __GTA_AMIGA_MOVIE_H__

/*
 * AmigaOS intro movie playback (movies/Logo.mpg, movies/GTAtitles.mpg).
 *
 * Optional: video needs mpegv.library 2+, sound needs mpega.library. Neither is
 * shipped with the game. Without mpegv.library (or without the files) the
 * movies are skipped; without mpega.library they play muted.
 *
 * Call after CGame::InitialiseOnceAfterRW(): sound uses the game's AHI mixer.
 * AmigaOS only.
 */

/* half: decode at half size (mpegv 2.6+). */
void AmigaPlayIntroMovies(bool half);

#endif // __GTA_AMIGA_MOVIE_H__
