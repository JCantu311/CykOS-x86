#include <fenv.h>

/* The x87 control word holds the rounding mode in bits 10-11 and the
 * exception masks in bits 0-5; its status word holds the raised flags.
 * MXCSR keeps the same flags in bits 0-5, the masks in bits 7-12 and the
 * rounding mode in bits 13-14. Both units are kept in step. */

static int has_sse(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned int a = 1, b, c, d;
        __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
        cached = (d >> 25) & 1u;
    }
    return cached;
}

static unsigned int get_mxcsr(void) {
    unsigned int m;
    __asm__ volatile("stmxcsr %0" : "=m"(m));
    return m;
}

static void set_mxcsr(unsigned int m) {
    __asm__ volatile("ldmxcsr %0" : : "m"(m));
}

int feclearexcept(int excepts) {
    excepts &= FE_ALL_EXCEPT;
    if (!excepts) return 0;
    fenv_t env;
    __asm__ volatile("fnstenv %0" : "=m"(env));
    env.__status_word &= (unsigned short)~excepts;
    __asm__ volatile("fldenv %0" : : "m"(env));
    if (has_sse()) set_mxcsr(get_mxcsr() & ~(unsigned int)excepts);
    return 0;
}

int fetestexcept(int excepts) {
    unsigned short sw;
    __asm__ volatile("fnstsw %0" : "=am"(sw));
    unsigned int flags = sw;
    if (has_sse()) flags |= get_mxcsr();
    return (int)(flags & (unsigned int)excepts & FE_ALL_EXCEPT);
}

int fegetexceptflag(fexcept_t* flagp, int excepts) {
    *flagp = (fexcept_t)fetestexcept(excepts);
    return 0;
}

int fesetexceptflag(const fexcept_t* flagp, int excepts) {
    excepts &= FE_ALL_EXCEPT;
    fenv_t env;
    __asm__ volatile("fnstenv %0" : "=m"(env));
    env.__status_word = (unsigned short)((env.__status_word & ~excepts) | (*flagp & excepts));
    __asm__ volatile("fldenv %0" : : "m"(env));
    if (has_sse()) set_mxcsr((get_mxcsr() & ~(unsigned int)excepts) | (*flagp & (unsigned int)excepts));
    return 0;
}

int feraiseexcept(int excepts) {
    excepts &= FE_ALL_EXCEPT;
    if (!excepts) return 0;
    /* Set the flags and let fwait deliver any that are unmasked. */
    fenv_t env;
    __asm__ volatile("fnstenv %0" : "=m"(env));
    env.__status_word |= (unsigned short)excepts;
    __asm__ volatile("fldenv %0" : : "m"(env));
    __asm__ volatile("fwait");
    return 0;
}

int fegetround(void) {
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    return cw & 0xc00;
}

int fesetround(int round) {
    if (round & ~0xc00) return -1;
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    cw = (unsigned short)((cw & ~0xc00) | round);
    __asm__ volatile("fldcw %0" : : "m"(cw));
    if (has_sse()) set_mxcsr((get_mxcsr() & ~0x6000u) | ((unsigned int)round << 3));
    return 0;
}

int fegetenv(fenv_t* envp) {
    __asm__ volatile("fnstenv %0" : "=m"(*envp));
    /* fnstenv masks every exception; restore the caller's control word. */
    __asm__ volatile("fldcw %0" : : "m"(envp->__control_word));
    envp->__mxcsr = has_sse() ? get_mxcsr() : 0x1f80u;
    return 0;
}

int feholdexcept(fenv_t* envp) {
    fegetenv(envp);
    fenv_t env = *envp;
    env.__status_word &= (unsigned short)~FE_ALL_EXCEPT;
    env.__control_word |= FE_ALL_EXCEPT;
    __asm__ volatile("fldenv %0" : : "m"(env));
    if (has_sse()) set_mxcsr((envp->__mxcsr & ~(unsigned int)FE_ALL_EXCEPT) | ((unsigned int)FE_ALL_EXCEPT << 7));
    return 0;
}

int fesetenv(const fenv_t* envp) {
    fenv_t env;
    __asm__ volatile("fnstenv %0" : "=m"(env));
    unsigned int mxcsr;
    if (envp == FE_DFL_ENV) {
        env.__control_word = (unsigned short)((env.__control_word & ~0xf3fu) | 0x37f);
        env.__status_word &= (unsigned short)~0x3fu;
        mxcsr = 0x1f80u;
    } else {
        env.__control_word = envp->__control_word;
        env.__status_word = envp->__status_word;
        mxcsr = envp->__mxcsr;
    }
    __asm__ volatile("fldenv %0" : : "m"(env));
    if (has_sse()) set_mxcsr(mxcsr);
    return 0;
}

int feupdateenv(const fenv_t* envp) {
    int raised = fetestexcept(FE_ALL_EXCEPT);
    fesetenv(envp);
    feraiseexcept(raised);
    return 0;
}

int fegetexcept(void) {
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    return ~cw & FE_ALL_EXCEPT;
}

int feenableexcept(int excepts) {
    excepts &= FE_ALL_EXCEPT;
    int old = fegetexcept();
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    cw &= (unsigned short)~excepts;
    __asm__ volatile("fldcw %0" : : "m"(cw));
    if (has_sse()) set_mxcsr(get_mxcsr() & ~((unsigned int)excepts << 7));
    return old;
}

int fedisableexcept(int excepts) {
    excepts &= FE_ALL_EXCEPT;
    int old = fegetexcept();
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    cw |= (unsigned short)excepts;
    __asm__ volatile("fldcw %0" : : "m"(cw));
    if (has_sse()) set_mxcsr(get_mxcsr() | ((unsigned int)excepts << 7));
    return old;
}
