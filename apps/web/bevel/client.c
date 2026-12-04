// What a program links to use the page engine library (web_lib.h): web_lib_open, and a stub for
// each of the engine's functions that calls the library's.
#include <stddef.h>
#include "web_lib.h"

static const web_lib_t *s_lib;

// The engine lays pages out and paints them on the program's main task, which needs more than the 8 KB
// a small program gets
BV_STACK_SIZE(32768);

int web_lib_open(const bevel_api_t *os)
{
    (void)*(volatile const int *)&bv_stack_size;    // keeps the section
    if (s_lib) return 0;
    const void *got = NULL;
    if (!os || os->version < 8 || os->lib_open(WEB_LIB_PATH, &got) || !got) return -1;
    const web_lib_t *l = (const web_lib_t *)got;
    if (l->version != WEB_LIB_VERSION || l->size != sizeof(web_lib_t)) {
        os->log("[web] /System/Web.lib is another version than this program's");
        return -1;
    }
    s_lib = l;
    return 0;
}

#define F(r, n, p, a) r n p { return s_lib->n a; }
#define V(n, p, a) void n p { s_lib->n a; }
WEB_LIB_FUNCS(F, V)
#undef F
#undef V
