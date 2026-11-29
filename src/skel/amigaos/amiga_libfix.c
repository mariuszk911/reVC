/*
 * Workarounds for the AmigaOS 68k C library (libnix / bebbo's amiga-gcc).
 *
 * This file must be compiled with -fno-builtin (see build/amigaos/build.py):
 * without it gcc turns "(float)sin(x)" straight back into a call to sinf,
 * i.e. into infinite recursion.
 *
 * Float math. The toolchain's generic libm float functions (sqrtf, cosf,
 * sinf, atan2f, fmodf, ...) are soft-float code that returns the result in
 * d0, while every -mhard-float caller reads the result from fp0 and gets
 * whatever was left there. libnix only ships the double FPU functions
 * (libm881), so the *f calls fall through to the broken library. Symptoms
 * are garbage/stale values in anything that normalises or rotates: the 3D
 * view rotated by 90 degrees on the RTCW port, and here the entity/frame
 * matrices (librw Matrix::rotate) went to 1.59e15.
 *
 * Each float function is routed through the double version, which returns in
 * fp0. sqrtf goes through __builtin_sqrt so it is not turned into a recursive
 * sqrtf call. Only *f whose backing double is hard-float (libm881) is provided;
 * omitting one is deliberate -- routing it through a soft lib__m__ double is the
 * same bug one level down (see round/copysign). verify-libfix guards this.
 *
 * See tests/amigaos/floatmath_test.c: the current link reports 5 WRONG, and
 * the same test with these overrides reports 0 WRONG.
 */
#include <math.h>
#include <string.h>

/* log2/log2f are macros in this libnix <math.h>. */
#undef log2
#undef log2f

/* ---- basic ------------------------------------------------------------- */
float sqrtf(float x)           { return (float)__builtin_sqrt((double)x); }
/* ---- sin / cos / tan --------------------------------------------------- *
 * libm881's double sin()/cos()/tan() can route through mathieeedoubtrans on
 * OS 3.2, which (when 68060.library's fpsp.resource is present, e.g. Amiberry)
 * switches to a large-argument reduction above ~15*pi that needs 80-bit
 * precision and returns garbage (-3e12 water-wave heights). So both the double
 * and the float entry points are defined here and never reach libm881.
 *
 * Two back ends, chosen once at first use:
 *  - HW:   FSIN/FCOS/FTAN in 80-bit extended. Correct for any argument on
 *          Amiberry (FPSP / native emulation), a single JIT'd op on Emu68, and
 *          native on 68881/882.
 *  - SOFT: FSIN/FCOS/FTAN are NOT implemented by the 68040/68060 FPU; they
 *          trap into 68040.library / 68060.library (FPSP). If that library is
 *          absent the instruction is a line-F crash, and where present every
 *          call costs an exception. So when a 040/060 is reported and no
 *          support library is found we use a pure-arithmetic fdlibm-style
 *          kernel (FADD/FMUL only, native everywhere) with Cody-Waite
 *          reduction. Override with amigaTrigForce() (REVC_TRIG=0/1). */
#include <exec/execbase.h>
#include <proto/exec.h>

extern struct ExecBase *SysBase;

static int trig_hw = -1;	/* -1 = not probed yet */

static int trig_probe(void)
{
	int hw = 1;
	UWORD a = SysBase->AttnFlags;

	if(a & (AFF_68040 | AFF_68060)){
		hw = 0;
		Forbid();
		if(FindName(&SysBase->LibList, (STRPTR)"68040.library") ||
		   FindName(&SysBase->LibList, (STRPTR)"68060.library"))
			hw = 1;
		Permit();
	}
	return hw;
}

/* mode: -1 auto-detect, 0 force software kernel, 1 force FPU instructions. */
void amigaTrigForce(int mode)
{
	trig_hw = (mode < 0) ? trig_probe() : (mode ? 1 : 0);
}

int amigaTrigIsHW(void)
{
	if(trig_hw < 0)
		trig_hw = trig_probe();
	return trig_hw;
}

static double hw_sin(double x)
{
	double r;
	__asm__("fsin%.x %1,%0" : "=f"(r) : "f"(x));
	return r;
}
static double hw_cos(double x)
{
	double r;
	__asm__("fcos%.x %1,%0" : "=f"(r) : "f"(x));
	return r;
}
static double hw_tan(double x)
{
	double r;
	__asm__("ftan%.x %1,%0" : "=f"(r) : "f"(x));
	return r;
}

/* fdlibm __kernel_sin / __kernel_cos, valid for |r| <= pi/4. */
static double k_sin(double r)
{
	double z = r * r;
	return r + r * z * (-1.66666666666666324348e-01 + z * (8.33333333332248946124e-03 +
	       z * (-1.98412698298579493134e-04 + z * (2.75573137070700676789e-06 +
	       z * (-2.50507602534068634195e-08 + z * 1.58969099521155010221e-10)))));
}
static double k_cos(double r)
{
	double z = r * r;
	return 1.0 - 0.5 * z + z * z * (4.16666666666666019037e-02 + z * (-1.38888888888741095749e-03 +
	       z * (2.48015872894767294178e-05 + z * (-2.75573143513906633035e-07 +
	       z * (2.08757232129817482790e-09 + z * -1.13596475577881948265e-11)))));
}

/* Reduce x to r in [-pi/4, pi/4]; returns the quadrant (0..3) in *q.
 * Three-part pi/2 (Cody-Waite): n*pio2_1 is exact for |n| < 2^20. Larger
 * |x| is first folded by whole turns (precision is meaningless there anyway);
 * above 1e9 rad the result is 0 rather than garbage. inf/NaN -> NaN. */
static double trig_reduce(double x, int *q)
{
	const double twopi = 6.28318530717958647693;
	double n, r;
	long k;

	*q = 0;
	if(x != x || x - x != 0.0){	/* NaN / inf */
		return x - x;
	}
	if(x > 1.0e9 || x < -1.0e9)
		return 0.0;
	if(x > 1.0e6 || x < -1.0e6)
		x -= twopi * (double)(long)(x / twopi);
	n = x * 6.36619772367581382433e-01;	/* 2/pi */
	k = (long)(n + (n < 0.0 ? -0.5 : 0.5));
	n = (double)k;
	r = x - n * 1.57079632673412561417e+00;		/* pio2_1  */
	r -= n * 6.07710050650619224932e-11;		/* pio2_1t */
	r -= n * 2.02226624879595063154e-21;		/* pio2_2t */
	*q = (int)(k & 3);
	return r;
}

static double sw_sin(double x)
{
	int q;
	double r = trig_reduce(x, &q);
	switch(q){
	case 0: return k_sin(r);
	case 1: return k_cos(r);
	case 2: return -k_sin(r);
	default: return -k_cos(r);
	}
}
static double sw_cos(double x)
{
	int q;
	double r = trig_reduce(x, &q);
	switch(q){
	case 0: return k_cos(r);
	case 1: return -k_sin(r);
	case 2: return -k_cos(r);
	default: return k_sin(r);
	}
}
static double sw_tan(double x)
{
	int q;
	double r = trig_reduce(x, &q);
	double s = k_sin(r), c = k_cos(r);
	return (q & 1) ? -c / s : s / c;
}

double sin(double x) { return amigaTrigIsHW() ? hw_sin(x) : sw_sin(x); }
double cos(double x) { return amigaTrigIsHW() ? hw_cos(x) : sw_cos(x); }
double tan(double x) { return amigaTrigIsHW() ? hw_tan(x) : sw_tan(x); }
float sinf(float x)  { return (float)sin((double)x); }
float cosf(float x)  { return (float)cos((double)x); }
float tanf(float x)  { return (float)tan((double)x); }
float asinf(float x)           { return (float)asin(x); }
float acosf(float x)           { return (float)acos(x); }
float atanf(float x)           { return (float)atan(x); }
float atan2f(float y, float x) { return (float)atan2(y, x); }
float floorf(float x)          { return (float)floor(x); }
float ceilf(float x)           { return (float)ceil(x); }
float rintf(float x)           { return (float)rint(x); }
float fmodf(float x, float y)  { return (float)fmod(x, y); }
float powf(float x, float y)   { return (float)pow(x, y); }
float expf(float x)            { return (float)exp(x); }
float logf(float x)            { return (float)log(x); }
float log10f(float x)          { return (float)log10(x); }
float log2f(float x)           { return (float)log2((double)x); }
double log2(double x)          { return log(x) / 0.69314718055994530942; }

/* ---- rounding / sign --------------------------------------------------- */
/* libm881 lacks round() and copysign(), so those fall back to lib__m__ (soft
 * ABI: result in d0, hard-float callers read fp0). Define them here. */
double round(double x)
{
	return trunc(x + copysign(0.5, x));
}
double copysign(double x, double y)
{
	unsigned int ux[2], uy[2];
	memcpy(ux, &x, sizeof(ux));
	memcpy(uy, &y, sizeof(uy));
	ux[0] = (ux[0] & 0x7fffffffu) | (uy[0] & 0x80000000u);
	memcpy(&x, ux, sizeof(x));
	return x;
}
float roundf(float x)          { return (float)round(x); }
float truncf(float x)          { return (float)trunc(x); }
float copysignf(float x, float y) { return (float)copysign(x, y); }

/* fabsf must clear the sign bit: the naive `x < 0 ? -x : x` returns -0.0 for
 * -0.0 and leaves a NaN's sign set. Bit-clear instead (no libm call, exact). */
float fabsf(float x)
{
	unsigned int u;
	memcpy(&u, &x, sizeof(u));
	u &= 0x7fffffffu;
	memcpy(&x, &u, sizeof(x));
	return x;
}

/* ---- hyperbolic -------------------------------------------------------- */
float sinhf(float x)           { return (float)sinh(x); }
float coshf(float x)           { return (float)cosh(x); }
float tanhf(float x)           { return (float)tanh(x); }

/* ---- power / root / misc ---------------------------------------------- */
float ldexpf(float x, int e)   { return (float)ldexp(x, e); }

/* fmaxf/fminf: plain FPU compares, no libm (C99 NaN rules: a quiet NaN loses). */
float fmaxf(float x, float y)  { return x > y ? x : (x != x ? y : (y != y ? x : y)); }
float fminf(float x, float y)  { return x < y ? x : (x != x ? y : (y != y ? x : y)); }

/* modff/frexpf take an out-parameter. */
float modff(float x, float *ip)
{
	double t = trunc((double)x);
	*ip = (float)t;
	return (float)((double)x - t);
}

float frexpf(float x, int *e)
{
	int de;
	double dm = frexp((double)x, &de);
	*e = de;
	return (float)dm;
}
