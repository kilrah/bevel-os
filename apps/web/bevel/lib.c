// The page engine library's entry (web_lib.h): the OS loads /System/Web.lib into a program that
// asks for it (lib_open) and calls this, which hands back the table of the engine's functions.
#include <stddef.h>
#include "web_lib.h"

const bevel_api_t *web_os;      // the OS's table, for the view (view.c)

static const web_lib_t s_lib = {
    WEB_LIB_VERSION, sizeof(web_lib_t),
#define F(r, n, p, a) n,
#define V(n, p, a) n,
    WEB_LIB_FUNCS(F, V)
#undef F
#undef V
};

__attribute__((visibility("default"))) int web_lib_entry(int magic, char **argv)
{
    if (magic != BV_LIB_MAGIC || !argv) return -1;
    web_os = (const bevel_api_t *)argv[0];
    *(const web_lib_t **)argv[1] = &s_lib;
    return 0;
}
