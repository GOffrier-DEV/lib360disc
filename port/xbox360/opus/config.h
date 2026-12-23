/* Configuration of libopus 1.6.1 for Xenon: float, plain C. The sources are CELT_SOURCES, SILK_SOURCES and
 * SILK_SOURCES_FLOAT, OPUS_SOURCES and OPUS_SOURCES_FLOAT of its *_sources.mk, compiled with -DHAVE_CONFIG_H. */
#define OPUS_BUILD 1
/* Not VAR_ARRAYS: RXDK's clang restores the stack pointer after a block with such an array with a back chain of 32 bits at the old
 * place (it is one of 64 at the new one), and the function returns with parts of the array as its stack pointer. What alloca gives
 * stays until the function returns, that is right. -fno-inline-functions: in another function it would be a block again. */
#define USE_ALLOCA 1
#define alloca __builtin_alloca
#define HAVE_LRINT 1
#define HAVE_LRINTF 1
#define FLOAT_APPROX 1
#define PACKAGE_VERSION "1.6.1"
