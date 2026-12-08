/* assert.h has no include guard: each inclusion redefines assert() for the
 * current NDEBUG setting (C11 7.2). */
#undef assert

#ifdef NDEBUG
#define assert(expression) ((void)0)
#else
#ifdef __cplusplus
extern "C" {
#endif
__attribute__((__noreturn__))
void __assert_fail(const char* expression, const char* file,
                   unsigned int line, const char* function);
#ifdef __cplusplus
}
#endif
#define assert(expression) \
    ((expression) ? (void)0 : \
     __assert_fail(#expression, __FILE__, __LINE__, __func__))
#endif

#if !defined(__cplusplus) && defined(__STDC_VERSION__) && \
    __STDC_VERSION__ >= 201112L && __STDC_VERSION__ < 202311L
#undef static_assert
#define static_assert _Static_assert
#endif
