/*
 * ogles2_screencycle -- reproduce reVC's ogles2 video-mode switch without
 * the game.
 *
 * reVC (ogles2 build) crashes the machine (memory-list corruption, then a
 * reboot) a few hundred frames after its third screen opens, whether each
 * switch recreates the GL context or keeps one context and retargets it.
 * This program does the same screen work with a trivial scene:
 *
 *   for each of SCREENS screens (sizes cycle through a list):
 *     open a 32-bit P96 screen + borderless backdrop window
 *     retarget:  first screen creates the one context (OGLES2_CCT_WINDOW),
 *                later ones aglSetParams2(OGLES2_CCT_WINDOW, newWin)
 *     recreate:  destroy the context, create a new one on the new window
 *     upload TEXTURES 256x256 textures (like the menu's texture reload)
 *     draw a textured, rotating quad for FRAMES frames
 *     delete the textures, close the previous screen
 *
 * Usage: ogles2_screencycle [retarget|recreate|modeid|relink] [FRAMES] [SCREENS]
 *   modeid: like recreate, but ogles2 opens the screen (OGLES2_CCT_MODEID).
 *   relink: like retarget, but on every screen also links reVC's 8 programs
 *           (ogles2_revc_shaders.h), a white texture and two buffers, and
 *           deletes them before the next screen, as reVC's backend does.
 * Every step is logged, flushed, to PROGDIR:screencycle.log. Esc or Ctrl-C
 * stops it.
 *
 * Build (bebbo amiga-gcc, from the ogles2 SDK's examples Makefile flags):
 *   m68k-amigaos-gcc -O2 -m68020 -m68881 -mcrt=clib2 -fno-builtin \
 *     -I<sdk>/include ogles2_screencycle.c -L<sdk>/lib -logles2 -lm881 \
 *     -o ogles2_screencycle
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>

#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/displayinfo.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <inline/macros.h>
#include <proto/ogles2.h>

#include "ogles2_revc_shaders.h"

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;

/* Picasso96API.library p96GetModeIDAttr (LVO -84); see reVC AmigaVideo.cpp. */
#define P96IDA_BYTESPERPIXEL 3
#define P96IDA_ISP96         6
static struct Library *P96Base;
#define p96GetModeIDAttr(mode, attr) \
	LP2(0x54, ULONG, p96GetModeIDAttr, ULONG, mode, d0, ULONG, attr, d1, , P96Base)

static FILE *g_logFile;

static void
lg(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
	if(g_logFile){
		va_start(ap, fmt);
		vfprintf(g_logFile, fmt, ap);
		va_end(ap);
		fputc('\n', g_logFile);
		fflush(g_logFile);
	}
}

static const char *vs_src =
	"attribute vec2 a_pos;\n"
	"attribute vec2 a_uv;\n"
	"uniform float u_angle;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"    float c = cos(u_angle), s = sin(u_angle);\n"
	"    gl_Position = vec4(c * a_pos.x - s * a_pos.y, s * a_pos.x + c * a_pos.y, 0.5, 1.0);\n"
	"    v_uv = a_uv;\n"
	"}\n";
static const char *fs_src =
	"precision mediump float;\n"
	"uniform sampler2D u_tex;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"    gl_FragColor = texture2D(u_tex, v_uv);\n"
	"}\n";

static GLuint
compile(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type);
	GLint ok = 0;
	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if(!ok){
		char log[256];
		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		lg("shader: %s", log);
	}
	return s;
}

static GLuint
linkSources(const char *vsrc, const char *fsrc)
{
	GLuint vs = compile(GL_VERTEX_SHADER, vsrc), fs = compile(GL_FRAGMENT_SHADER, fsrc);
	GLuint p = glCreateProgram();
	GLint ok = 0;
	glAttachShader(p, vs);
	glAttachShader(p, fs);
	glBindAttribLocation(p, 0, "a_pos");
	glBindAttribLocation(p, 1, "a_uv");
	glBindAttribLocation(p, 2, "a_color");
	glBindAttribLocation(p, 3, "a_tex0");
	glBindAttribLocation(p, 4, "a_normal");
	glBindAttribLocation(p, 5, "a_weights");
	glBindAttribLocation(p, 6, "a_indices");
	glLinkProgram(p);
	glDeleteShader(vs);
	glDeleteShader(fs);
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if(!ok){
		char log[256];
		glGetProgramInfoLog(p, sizeof(log), NULL, log);
		lg("link: %s", log);
		glDeleteProgram(p);
		return 0;
	}
	return p;
}

static GLuint
linkProgram(void)
{
	return linkSources(vs_src, fs_src);
}

#define NUM_REVC (int)(sizeof(revc_progs) / sizeof(revc_progs[0]))

/* reVC's per-DEVICEINIT objects: its programs, the white texture, buffers. */
static GLuint revcProg[NUM_REVC], revcWhite, revcBuf[2];

static int
revcCreate(int s)
{
	static const unsigned int white = 0xFFFFFFFFu;
	int i;
	for(i = 0; i < NUM_REVC; i++){
		revcProg[i] = linkSources(revc_progs[i].vs, revc_progs[i].fs);
		if(!revcProg[i]){
			lg("[%d] reVC program %s failed", s, revc_progs[i].name);
			return 0;
		}
		glUseProgram(revcProg[i]);
		glGetUniformLocation(revcProg[i], "u_mvp");
		glGetUniformLocation(revcProg[i], "u_bones");
	}
	glGenTextures(1, &revcWhite);
	glBindTexture(GL_TEXTURE_2D, revcWhite);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
	glGenBuffers(2, revcBuf);
	glBindBuffer(GL_ARRAY_BUFFER, revcBuf[0]);
	glBufferData(GL_ARRAY_BUFFER, 64 * 1024, NULL, GL_DYNAMIC_DRAW);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, revcBuf[1]);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, 16 * 1024, NULL, GL_DYNAMIC_DRAW);
	lg("[%d] %d reVC programs linked", s, NUM_REVC);
	return 1;
}

static void
revcDestroy(int s)
{
	int i;
	for(i = 0; i < NUM_REVC; i++)
		if(revcProg[i]) glDeleteProgram(revcProg[i]);
	memset(revcProg, 0, sizeof(revcProg));
	glDeleteTextures(1, &revcWhite);
	glDeleteBuffers(2, revcBuf);
	lg("[%d] reVC programs deleted", s);
}

/* A 32-bit P96 mode ID of exactly w x h, or INVALID_ID. */
static ULONG
findMode(int w, int h)
{
	ULONG id = INVALID_ID, best = INVALID_ID;
	while((id = NextDisplayInfo(id)) != INVALID_ID){
		struct DimensionInfo dims;
		if(!GetDisplayInfoData(NULL, (APTR)&dims, sizeof(dims), DTAG_DIMS, id))
			continue;
		if(dims.Nominal.MaxX - dims.Nominal.MinX + 1 != w ||
		   dims.Nominal.MaxY - dims.Nominal.MinY + 1 != h)
			continue;
		if(P96Base && p96GetModeIDAttr(id, P96IDA_ISP96)){
			if(p96GetModeIDAttr(id, P96IDA_BYTESPERPIXEL) == 4)
				return id;
		}else if(dims.MaxDepth >= 24 && best == INVALID_ID)
			best = id;
	}
	return best;
}

struct Target { struct Screen *scr; struct Window *win; UWORD *ptr; };

static int
openTarget(struct Target *t, ULONG id, int w, int h)
{
	memset(t, 0, sizeof(*t));
	t->scr = OpenScreenTags(NULL, SA_DisplayID, id, SA_Width, (ULONG)w, SA_Height, (ULONG)h,
	                        SA_Depth, 24, SA_Type, CUSTOMSCREEN, SA_Quiet, TRUE,
	                        SA_ShowTitle, FALSE, SA_Draggable, FALSE, SA_Exclusive, TRUE,
	                        SA_Title, (ULONG)"screencycle", TAG_DONE);
	if(!t->scr)
		return 0;
	t->win = OpenWindowTags(NULL, WA_CustomScreen, (ULONG)t->scr, WA_Left, 0, WA_Top, 0,
	                        WA_Width, (ULONG)t->scr->Width, WA_Height, (ULONG)t->scr->Height,
	                        WA_Backdrop, TRUE, WA_Borderless, TRUE, WA_Activate, TRUE,
	                        WA_RMBTrap, TRUE, WA_SimpleRefresh, TRUE, WA_NoCareRefresh, TRUE,
	                        WA_IDCMP, IDCMP_RAWKEY, TAG_DONE);
	if(!t->win){
		CloseScreen(t->scr);
		t->scr = NULL;
		return 0;
	}
	t->ptr = (UWORD *)AllocMem(6 * sizeof(UWORD), MEMF_CHIP | MEMF_CLEAR);
	if(t->ptr)
		SetPointer(t->win, t->ptr, 1, 16, 0, 0);
	ScreenToFront(t->scr);
	return 1;
}

static void
closeTarget(struct Target *t)
{
	if(t->win){
		if(t->ptr) ClearPointer(t->win);
		CloseWindow(t->win);
	}
	if(t->scr) CloseScreen(t->scr);
	if(t->ptr) FreeMem(t->ptr, 6 * sizeof(UWORD));
	memset(t, 0, sizeof(*t));
}

static BOOL
wantQuit(struct Window *w)
{
	struct IntuiMessage *m;
	BOOL q = FALSE;
	if(SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
		q = TRUE;
	if(w)
		while((m = (struct IntuiMessage *)GetMsg(w->UserPort))){
			if(m->Class == IDCMP_RAWKEY && m->Code == 0x45)
				q = TRUE;
			ReplyMsg((struct Message *)m);
		}
	return q;
}

#define NUM_TEX 40

int
main(int argc, char **argv)
{
	static const int sizes[][2] = {
		{ 1368, 768 }, { 1920, 1080 }, { 1280, 1024 }, { 640, 480 },
		{ 1920, 1200 }, { 1280, 720 }, { 800, 600 }, { 1024, 768 },
	};
	static const GLfloat quad[] = {
		-0.6f, -0.6f, 0.0f, 0.0f,   0.6f, -0.6f, 1.0f, 0.0f,
		-0.6f,  0.6f, 0.0f, 1.0f,   0.6f,  0.6f, 1.0f, 1.0f,
	};
	const char *mode = argc > 1 ? argv[1] : "retarget";
	int frames = argc > 2 ? atoi(argv[2]) : 600;
	int screens = argc > 3 ? atoi(argv[3]) : 8;
	int relink = strcmp(mode, "relink") == 0;
	int retarget = relink || strcmp(mode, "retarget") == 0;
	int modeid = strcmp(mode, "modeid") == 0;
	struct Target cur, prev;
	void *ctx = NULL;
	ULONG err = 0;
	GLuint prog = 0, vbo = 0, tex[NUM_TEX];
	GLint angleLoc = -1;
	unsigned char *pix;
	float angle = 0.0f;
	int rc = 20, s, i, f;

	memset(&cur, 0, sizeof(cur));
	memset(&prev, 0, sizeof(prev));
	IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR)"intuition.library", 39);
	GfxBase = (struct GfxBase *)OpenLibrary((STRPTR)"graphics.library", 39);
	P96Base = OpenLibrary((STRPTR)"Picasso96API.library", 2);
	g_logFile = fopen("PROGDIR:screencycle.log", "w");
	pix = (unsigned char *)malloc(256 * 256 * 4);
	if(!IntuitionBase || !GfxBase || !pix)
		goto out;
	if(!OGLES2Open()){
		lg("OGLES2Open failed");
		goto out;
	}
	lg("mode %s, %d frames per screen, %d screens, P96 %s", mode, frames, screens,
	   P96Base ? "yes" : "no");

	for(s = 0; s < screens; s++){
		int w = sizes[s % 8][0], h = sizes[s % 8][1];
		ULONG id = findMode(w, h);
		lg("[%d] %dx%d id 0x%08lx", s, w, h, (unsigned long)id);
		if(id == INVALID_ID){
			lg("[%d] no 32-bit mode, skipped", s);
			continue;
		}

		if(modeid){
			if(ctx){
				lg("[%d] destroy context", s);
				aglDestroyContext(ctx);
				ctx = NULL;
			}
			ctx = aglCreateContextTags2(&err, OGLES2_CCT_MODEID, id, OGLES2_CCT_DEPTH, 16,
			                            OGLES2_CCT_STENCIL, 0, TAG_DONE);
			lg("[%d] MODEID context %p (err %lu)", s, ctx, (unsigned long)err);
			if(!ctx) goto out;
			aglMakeCurrent(ctx);
		}else{
			if(!openTarget(&cur, id, w, h)){
				lg("[%d] screen open failed", s);
				goto out;
			}
			lg("[%d] screen %p window %p", s, cur.scr, cur.win);
			if(ctx && retarget){
				lg("[%d] retarget", s);
				aglSetParamsTags2(OGLES2_CCT_WINDOW, (ULONG)cur.win, TAG_DONE);
			}else{
				if(ctx){
					lg("[%d] destroy context", s);
					aglDestroyContext(ctx);
					ctx = NULL;
				}
				ctx = aglCreateContextTags2(&err, OGLES2_CCT_WINDOW, (ULONG)cur.win,
				                            OGLES2_CCT_DEPTH, 16, OGLES2_CCT_STENCIL, 0, TAG_DONE);
				lg("[%d] context %p (err %lu)", s, ctx, (unsigned long)err);
				if(!ctx) goto out;
				aglMakeCurrent(ctx);
			}
		}

		/* Program and quad buffer: once per context. */
		if(!prog || !retarget){
			prog = linkProgram();
			if(!prog) goto out;
			angleLoc = glGetUniformLocation(prog, "u_angle");
			glUseProgram(prog);
			glUniform1i(glGetUniformLocation(prog, "u_tex"), 0);
			glGenBuffers(1, &vbo);
			glBindBuffer(GL_ARRAY_BUFFER, vbo);
			glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
			glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), (const void *)0);
			glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat),
			                      (const void *)(2 * sizeof(GLfloat)));
			glEnableVertexAttribArray(0);
			glEnableVertexAttribArray(1);
		}

		if(relink){
			if(!revcCreate(s)) goto out;
			glUseProgram(prog);
			glBindBuffer(GL_ARRAY_BUFFER, vbo);
			glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), (const void *)0);
			glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat),
			                      (const void *)(2 * sizeof(GLfloat)));
		}

		{
			ULONG sw = 0, sh = 0;
			aglSetParamsTags2(OGLES2_CCT_GET_WIDTH, (ULONG)&sw, OGLES2_CCT_GET_HEIGHT, (ULONG)&sh,
			                  TAG_DONE);
			glViewport(0, 0, (GLsizei)sw, (GLsizei)sh);
			lg("[%d] surface %lux%lu", s, (unsigned long)sw, (unsigned long)sh);
		}

		/* Like the menu reload: many texture uploads per screen. */
		glGenTextures(NUM_TEX, tex);
		for(i = 0; i < NUM_TEX; i++){
			int x, y;
			for(y = 0; y < 256; y++)
				for(x = 0; x < 256; x++){
					unsigned char *p = pix + (y * 256 + x) * 4;
					p[0] = (unsigned char)(x ^ (i * 37));
					p[1] = (unsigned char)(y ^ (s * 53));
					p[2] = (unsigned char)((x + y) * (i + 1));
					p[3] = 255;
				}
			glBindTexture(GL_TEXTURE_2D, tex[i]);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix);
		}
		lg("[%d] %d textures uploaded", s, NUM_TEX);

		glEnable(GL_DEPTH_TEST);
		glClearColor(0.1f, 0.1f, 0.2f + 0.1f * (s % 4), 1.0f);
		for(f = 0; f < frames; f++){
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
			glBindTexture(GL_TEXTURE_2D, tex[(f / 10) % NUM_TEX]);
			glUniform1f(angleLoc, angle);
			glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
			aglSwapBuffers();
			angle += 0.02f;
			if(f % 100 == 0)
				lg("[%d] frame %d", s, f);
			if(wantQuit(cur.win)){
				lg("quit");
				rc = 5;
				goto out;
			}
		}

		glDeleteTextures(NUM_TEX, tex);
		lg("[%d] textures deleted", s);
		if(relink)
			revcDestroy(s);
		if(!retarget && prog){
			glDeleteBuffers(1, &vbo);
			glDeleteProgram(prog);
			prog = 0;
		}
		if(prev.win){
			lg("[%d] close previous screen", s);
			closeTarget(&prev);
		}
		prev = cur;
		memset(&cur, 0, sizeof(cur));
	}
	lg("done: %d screens survived", screens);
	rc = 0;
out:
	if(ctx){
		aglMakeCurrent(NULL);
		aglDestroyContext(ctx);
	}
	closeTarget(&cur);
	closeTarget(&prev);
	OGLES2Close();
	free(pix);
	if(g_logFile) fclose(g_logFile);
	if(P96Base) CloseLibrary(P96Base);
	if(GfxBase) CloseLibrary((struct Library *)GfxBase);
	if(IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
	return rc;
}
