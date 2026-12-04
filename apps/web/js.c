// Scripts: QuickJS and the document. This side gives the scripts a small set of primitives on the
// document's tree (a hidden object, "$n" in prelude.js); prelude.js builds the browser's objects on them
// (Node, Element, document, window, events, timers, fetch, XMLHttpRequest, localStorage).
//
// Every node a script has seen keeps its script object until the document is freed (n->js holds a
// reference), so the same node is always the same object and what scripts store on it stays. Scripts
// run in the program's window thread, between its events: web_run runs what is due.
#include <stdio.h>
#include <sys/stat.h>
#include "web_int.h"
#include "quickjs.h"

static web_host_t s_host;
void web_set_host(const web_host_t *h) { s_host = *h; }
int web_scripts_on(void) { return s_host.scripts; }
static uint32_t now_ms(void) { return s_host.now_ms ? s_host.now_ms() : 0; }
static void host_log(const char *s) { if (s_host.log) s_host.log(s); }
static int stack_limit(void);

// prelude.js, put into the program by the assembler (the build runs from the repository's top folder)
#ifdef BEVEL_OS
#define ASM_HIDDEN(s) ".hidden " s "\n"
#define ASM_BACK ".previous\n"
#else
#define ASM_HIDDEN(s) ""                // a test build on a PC (PE files have no hidden symbols, nor .previous)
#define ASM_BACK ".text\n"
#endif
__asm__(".section .rodata\n"
        ASM_HIDDEN("web_prelude") ".global web_prelude\nweb_prelude:\n"
        ".incbin \"apps/web/prelude.js\"\n"
        ASM_HIDDEN("web_prelude_end") ".global web_prelude_end\nweb_prelude_end:\n.byte 0\n"
        ASM_BACK);
extern const char web_prelude[], web_prelude_end[];

#ifdef BEVEL_OS
// QuickJS's asserts, and abort: end the program with a word in the log rather than hang
void __assert_func(const char *file, int line, const char *fn, const char *expr)
{
    char m[200];
    snprintf(m, sizeof(m), "[js] assertion failed: %s (%s:%d)\n", expr, file, line);
    host_log(m);
    exit(1);
}
void abort(void) { host_log("[js] abort\n"); exit(1); }
#endif

#define MEM_LIMIT (24 * 1024 * 1024)
#define RUN_LIMIT_MS 8000       // a script that runs longer than this is stopped
#define QUEUE_MAX 256

typedef struct js {
    web_doc_t *d;
    JSRuntime *rt;
    JSContext *ctx;
    JSValue protos[4];          // document, element, text, comment ($n.protos, from the prelude)
    JSValue hooks;              // the prelude's functions: dispatch, timers, fetchDone, ready
    web_node_t **wrapped; int nwrapped, capwrapped;
    web_node_t *queue[QUEUE_MAX]; int qres[QUEUE_MAX]; int nqueue, qpos;
    web_node_t *current;        // document.currentScript
    int phase;                  // 0: the page's scripts; 1: DOMContentLoaded sent; 2: load sent
    int failed;                 // the prelude did not start: no scripts on this page
    uint32_t deadline;
    int depth;                  // nested calls into the scripts (an event sent from a script)
    // what the scripts asked of the program
    char nav[1024]; char *nav_body; int nav_body_len, nav_on;
    int scroll_on, scroll_x, scroll_y;
    // localStorage's text: read before the scripts start, written after they return (store_dirty)
    char *store; int store_len, store_dirty;
} js_t;

static JSClassID s_node_class;

// ================================================================ memory, with sizes (for the limit and the GC)

#define HDR (2 * sizeof(size_t))         // the size, in front of each block (and keeps it 8-aligned)
static void *jm_malloc(JSMallocState *s, size_t size)
{
    if (s->malloc_size + size > s->malloc_limit) return NULL;
    size_t *p = malloc(size + HDR);
    if (!p) return NULL;
    p[0] = size;
    s->malloc_count++;
    s->malloc_size += size + HDR;
    return p + 2;
}
static void jm_free(JSMallocState *s, void *ptr)
{
    if (!ptr) return;
    size_t *p = (size_t *)ptr - 2;
    s->malloc_count--;
    s->malloc_size -= p[0] + HDR;
    free(p);
}
static void *jm_realloc(JSMallocState *s, void *ptr, size_t size)
{
    if (!ptr) return size ? jm_malloc(s, size) : NULL;
    if (!size) { jm_free(s, ptr); return NULL; }
    size_t *p = (size_t *)ptr - 2, old = p[0];
    if (s->malloc_size + size - old > s->malloc_limit) return NULL;
    size_t *q = realloc(p, size + HDR);
    if (!q) return NULL;
    q[0] = size;
    s->malloc_size += size - old;
    return q + 2;
}
static size_t jm_usable(const void *ptr) { return ptr ? ((const size_t *)ptr)[-2] : 0; }
static const JSMallocFunctions s_mf = {jm_malloc, jm_free, jm_realloc, jm_usable};

// ================================================================ helpers

static js_t *J_of(JSContext *ctx) { return JS_GetContextOpaque(ctx); }

// JS_ToInt32 into an int (int32_t is a long with this compiler)
static int to_int(JSContext *ctx, int *out, JSValueConst v)
{
    int32_t t = 0;
    int r = JS_ToInt32(ctx, &t, v);
    *out = (int)t;
    return r;
}

static void report(js_t *J, const char *what)
{
    JSContext *ctx = J->ctx;
    JSValue e = JS_GetException(ctx);
    const char *msg = JS_ToCString(ctx, e);
    const char *stack = NULL;
    JSValue st = JS_UNDEFINED;
    if (JS_IsError(ctx, e)) { st = JS_GetPropertyStr(ctx, e, "stack"); if (!JS_IsUndefined(st)) stack = JS_ToCString(ctx, st); }
    char m[600];
    snprintf(m, sizeof(m), "[js] %s: %s\n%s", what, msg ? msg : "?", stack ? stack : "");
    host_log(m);
    if (stack) JS_FreeCString(ctx, stack);
    JS_FreeValue(ctx, st);
    if (msg) JS_FreeCString(ctx, msg);
    JS_FreeValue(ctx, e);
}

static int interrupt(JSRuntime *rt, void *opaque)
{
    js_t *J = opaque;
    (void)rt;
    if ((int32_t)(now_ms() - J->deadline) > 0) { host_log("[js] a script ran too long and was stopped\n"); return 1; }
    return 0;
}

static void enter(js_t *J) { if (!J->depth++) J->deadline = now_ms() + RUN_LIMIT_MS; }
static void leave(js_t *J) { J->depth--; }

static void run_jobs(js_t *J)
{
    JSContext *c;
    for (int i = 0; i < 10000; i++) {
        int r = JS_ExecutePendingJob(J->rt, &c);
        if (r == 0) break;
        if (r < 0) report(J, "in a promise");
    }
}

static JSValue wrap(js_t *J, web_node_t *n)
{
    if (!n) return JS_NULL;
    if (n->js) return JS_DupValue(J->ctx, JS_MKPTR(JS_TAG_OBJECT, n->js));
    if (J->nwrapped == J->capwrapped) {
        int nc = J->capwrapped ? J->capwrapped * 2 : 256;
        web_node_t **nw = realloc(J->wrapped, nc * sizeof(*nw));
        if (!nw) return JS_ThrowOutOfMemory(J->ctx);
        J->wrapped = nw;
        J->capwrapped = nc;
    }
    int k = n->type == N_ELEM ? 1 : n->type == N_TEXT ? 2 : n->type == N_COMMENT ? 3 : 0;
    JSValue o = JS_NewObjectProtoClass(J->ctx, J->protos[k], s_node_class);
    if (JS_IsException(o)) return o;
    JS_SetOpaque(o, n);
    n->js = JS_VALUE_GET_PTR(o);        // the node keeps this reference
    J->wrapped[J->nwrapped++] = n;
    return JS_DupValue(J->ctx, o);
}

static web_node_t *node_of(JSContext *ctx, JSValueConst v) { return JS_GetOpaque(v, s_node_class); }

#define NODE(var, i) web_node_t *var = node_of(ctx, argv[i]); if (!var) return JS_ThrowTypeError(ctx, "not a node")
#define STR(var, i) const char *var = JS_ToCString(ctx, argv[i]); if (!var) return JS_EXCEPTION
#define FREE(var) JS_FreeCString(ctx, var)

// a node's text as it was before: a new copy in the arena
static void set_node_text(web_doc_t *d, web_node_t *n, const char *s, int len)
{
    n->text = ar_strndup(&d->ar, s, len);
    n->text_len = n->text ? len : 0;
}

// ================================================================ the primitives ($n)

static JSValue n_type(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    static const int t[] = {9, 1, 3, 8};
    if (n->type == N_ELEM && n->name && n->name[0] == '#') return JS_NewInt32(ctx, 11);    // a document fragment
    return JS_NewInt32(ctx, t[n->type]);
}

static JSValue n_name(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    return JS_NewString(ctx, n->type == N_ELEM && n->name ? n->name : "");
}

static JSValue n_rel(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    int which;
    if (to_int(ctx, &which, argv[1])) return JS_EXCEPTION;
    web_node_t *r = which == 0 ? n->parent : which == 1 ? n->first : which == 2 ? n->last : which == 3 ? n->next : n->prev;
    return wrap(J_of(ctx), r);
}

// the children (elements only: 1) as an array, in one call
static JSValue n_kids(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    int elems = JS_ToBool(ctx, argv[1]);
    JSValue a = JS_NewArray(ctx);
    uint32_t i = 0;
    for (web_node_t *c = n->first; c; c = c->next)
        if (!elems || c->type == N_ELEM) JS_SetPropertyUint32(ctx, a, i++, wrap(J_of(ctx), c));
    return a;
}

static JSValue n_attr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    STR(name, 1);
    const char *v = dom_attr(n, name);
    FREE(name);
    return v ? JS_NewString(ctx, v) : JS_NULL;
}

static JSValue n_set_attr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    if (n->type != N_ELEM) return JS_UNDEFINED;
    STR(name, 1);
    const char *v = JS_ToCString(ctx, argv[2]);
    if (!v) { FREE(name); return JS_EXCEPTION; }
    js_t *J = J_of(ctx);
    const char *old = dom_attr(n, name);
    if (!old || strcmp(old, v)) {
        dom_set_attr(J->d, n, name, v);
        // the value and checked attributes are the control's state until the user or a script changes it
        if (!strcmp(name, "value") && n->tag == T_input) n->value = NULL;
        dom_restyle_attr(J->d, n, name);
    }
    FREE(name);
    FREE(v);
    return JS_UNDEFINED;
}

static JSValue n_del_attr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    STR(name, 1);
    if (dom_attr(n, name)) dom_remove_attr(J_of(ctx)->d, n, name);
    FREE(name);
    return JS_UNDEFINED;
}

static JSValue n_attrs(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    JSValue a = JS_NewArray(ctx);
    uint32_t i = 0;
    for (attr_t *at = n->type == N_ELEM ? n->attrs : NULL; at; at = at->next) {
        JS_SetPropertyUint32(ctx, a, i++, JS_NewString(ctx, at->name));
        JS_SetPropertyUint32(ctx, a, i++, JS_NewString(ctx, at->value));
    }
    return a;
}

static JSValue n_text(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    int len;
    char *t = dom_text_raw(n, &len);
    if (!t) return JS_ThrowOutOfMemory(ctx);
    JSValue r = JS_NewStringLen(ctx, t, len);
    free(t);
    return r;
}

static void remove_children(web_doc_t *d, web_node_t *n)
{
    dom_restyle(d, n);
    while (n->first) dom_detach(n->first);
}

static JSValue n_set_text(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, argv[1]);
    if (!s) return JS_EXCEPTION;
    js_t *J = J_of(ctx);
    if (n->type == N_TEXT || n->type == N_COMMENT) {
        if ((size_t)n->text_len != len || memcmp(n->text, s, len)) { set_node_text(J->d, n, s, len); dom_restyle(J->d, n); }
    } else if (n->type == N_ELEM) {
        // the same text again is common (a counter shown on every update): leave the tree alone then
        if (!(n->first && n->first == n->last && n->first->type == N_TEXT && (size_t)n->first->text_len == len && !memcmp(n->first->text, s, len))) {
            remove_children(J->d, n);
            if (len) {
                web_node_t *t = dom_new(J->d, N_TEXT);
                if (t) { set_node_text(J->d, t, s, len); dom_insert(J->d, n, t, NULL); }
            }
        }
    }
    FREE(s);
    return JS_UNDEFINED;
}

static JSValue n_create(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    int type;
    if (to_int(ctx, &type, argv[0])) return JS_EXCEPTION;
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, argv[1]);
    if (!s) return JS_EXCEPTION;
    web_node_t *n = dom_new(J->d, type == 1 || type == 11 ? N_ELEM : type == 8 ? N_COMMENT : N_TEXT);
    if (!n) { FREE(s); return JS_ThrowOutOfMemory(ctx); }
    if (type == 1) {
        char name[48];
        int k = 0;
        for (; s[k] && k < (int)sizeof(name) - 1; k++) name[k] = lc((unsigned char)s[k]);
        name[k] = 0;
        n->tag = web_tag_id(name, k);
        n->name = n->tag ? web_tag_names[n->tag] : ar_strndup(&J->d->ar, name, k);
    } else if (type == 11) {
        n->name = "#document-fragment";
    } else set_node_text(J->d, n, s, len);
    FREE(s);
    return wrap(J, n);
}

static int is_fragment(const web_node_t *n) { return n->type == N_ELEM && n->name && n->name[0] == '#'; }

static JSValue n_insert(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(p, 0);
    NODE(c, 1);
    web_node_t *before = JS_IsNull(argv[2]) || JS_IsUndefined(argv[2]) ? NULL : node_of(ctx, argv[2]);
    if (before && before->parent != p) return JS_ThrowTypeError(ctx, "NotFoundError: the node before which to insert is not a child");
    if (dom_is_ancestor(c, p)) return JS_ThrowTypeError(ctx, "HierarchyRequestError: a node cannot go into itself");
    if (p->type == N_TEXT || p->type == N_COMMENT) return JS_ThrowTypeError(ctx, "HierarchyRequestError");
    js_t *J = J_of(ctx);
    if (is_fragment(c)) { while (c->first) dom_insert(J->d, p, c->first, before); }
    else dom_insert(J->d, p, c, before);
    return JS_UNDEFINED;
}

static JSValue n_remove(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(c, 0);
    js_t *J = J_of(ctx);
    if (c->parent) {
        if (J->d->focus && dom_is_ancestor(c, J->d->focus)) J->d->focus = NULL;
        dom_restyle(J->d, c->parent);
        dom_detach(c);
    }
    return JS_UNDEFINED;
}

static JSValue n_html(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    int len;
    char *t = dom_serialize(n, JS_ToBool(ctx, argv[1]), &len);
    if (!t) return JS_ThrowOutOfMemory(ctx);
    JSValue r = JS_NewStringLen(ctx, t, len);
    free(t);
    return r;
}

static JSValue n_set_html(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, argv[1]);
    if (!s) return JS_EXCEPTION;
    js_t *J = J_of(ctx);
    if (J->d->focus && dom_is_ancestor(n, J->d->focus) && J->d->focus != n) J->d->focus = NULL;
    remove_children(J->d, n);
    if (len) dom_parse_fragment(J->d, n, NULL, s, (int)len);
    FREE(s);
    return JS_UNDEFINED;
}

// insertAdjacentHTML: 0 beforebegin, 1 afterbegin, 2 beforeend, 3 afterend
static JSValue n_adjacent(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    int where;
    if (to_int(ctx, &where, argv[1])) return JS_EXCEPTION;
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, argv[2]);
    if (!s) return JS_EXCEPTION;
    js_t *J = J_of(ctx);
    if (where == 0 && n->parent) dom_parse_fragment(J->d, n->parent, n, s, (int)len);
    else if (where == 1) dom_parse_fragment(J->d, n, n->first, s, (int)len);
    else if (where == 2) dom_parse_fragment(J->d, n, NULL, s, (int)len);
    else if (where == 3 && n->parent) dom_parse_fragment(J->d, n->parent, n->next, s, (int)len);
    FREE(s);
    return JS_UNDEFINED;
}

static sel_list_t *selectors(JSContext *ctx, JSValueConst v)
{
    const char *s = JS_ToCString(ctx, v);
    if (!s) return NULL;
    sel_list_t *l = css_parse_selectors(J_of(ctx)->d, s);
    if (!l) JS_ThrowSyntaxError(ctx, "'%s' is not a valid selector", s);
    JS_FreeCString(ctx, s);
    return l;
}

static JSValue n_matches(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    sel_list_t *l = selectors(ctx, argv[1]);
    if (!l) return JS_EXCEPTION;
    return JS_NewBool(ctx, css_matches(J_of(ctx)->d, l, n));
}

// querySelector (all = 0) and querySelectorAll (1) under root
static JSValue n_select(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(root, 0);
    sel_list_t *l = selectors(ctx, argv[1]);
    if (!l) return JS_EXCEPTION;
    int all = JS_ToBool(ctx, argv[2]);
    js_t *J = J_of(ctx);
    JSValue a = all ? JS_NewArray(ctx) : JS_NULL;
    uint32_t i = 0;
    for (web_node_t *n = root->first ? root->first : NULL; n; n = dom_next(n, root)) {
        if (n->type != N_ELEM || !css_matches(J->d, l, n)) continue;
        if (!all) return wrap(J, n);
        JS_SetPropertyUint32(ctx, a, i++, wrap(J, n));
    }
    return a;
}

// getElementsByTagName ("*": all), getElementsByClassName (by = 1), getElementsByName (2): arrays
static JSValue n_by(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(root, 0);
    int by;
    if (to_int(ctx, &by, argv[1])) return JS_EXCEPTION;
    STR(what, 2);
    js_t *J = J_of(ctx);
    JSValue a = JS_NewArray(ctx);
    uint32_t i = 0;
    // class names: every word must be there
    char words[8][64];
    int nw = 0;
    if (by == 1)
        for (const char *p = what; *p && nw < 8;) {
            while (ws_char(*p)) p++;
            int k = 0;
            while (*p && !ws_char(*p)) { if (k < 63) words[nw][k++] = *p; p++; }
            words[nw][k] = 0;
            if (k) nw++;
        }
    for (web_node_t *n = root->first; n; n = dom_next(n, root)) {
        if (n->type != N_ELEM) continue;
        int ok;
        if (by == 0) ok = !strcmp(what, "*") || web_strieq(n->name, what);
        else if (by == 2) { const char *nm = dom_attr(n, "name"); ok = nm && !strcmp(nm, what); }
        else {
            ok = nw > 0 && n->cls;
            for (int w = 0; w < nw && ok; w++) {
                const char *c = n->cls;
                int wl = strlen(words[w]), found = 0;
                while (*c && !found) {
                    while (ws_char(*c)) c++;
                    const char *s = c;
                    while (*c && !ws_char(*c)) c++;
                    if (c - s == wl && !memcmp(s, words[w], wl)) found = 1;
                }
                ok = found;
            }
        }
        if (ok) JS_SetPropertyUint32(ctx, a, i++, wrap(J, n));
    }
    FREE(what);
    return a;
}

static JSValue n_by_id(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    STR(id, 0);
    js_t *J = J_of(ctx);
    web_node_t *found = NULL;
    for (web_node_t *n = J->d->root; n; n = dom_next(n, J->d->root))
        if (n->type == N_ELEM && n->id && !strcmp(n->id, id)) { found = n; break; }
    FREE(id);
    return wrap(J, found);
}

// form controls
static JSValue n_value(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    if (n->type != N_ELEM) return JS_NewString(ctx, "");
    if (n->tag == T_option) {
        const char *v = dom_attr(n, "value");
        if (v) return JS_NewString(ctx, v);
        return n_text(ctx, this_val, argc, argv);
    }
    if (n->tag == T_input || n->tag == T_textarea || n->tag == T_select) {
        if (n->tag == T_input && !n->value) {
            const char *t = dom_attr(n, "type"), *v = dom_attr(n, "value");
            if (!v && t && (web_strieq(t, "checkbox") || web_strieq(t, "radio"))) return JS_NewString(ctx, "on");
            if (!v && t && web_strieq(t, "range")) {
                // the middle of the range
                const char *mn = dom_attr(n, "min"), *mx = dom_attr(n, "max");
                int a = mn ? atoi(mn) : 0, b = mx ? atoi(mx) : 100;
                char buf[16];
                snprintf(buf, sizeof(buf), "%d", b < a ? a : a + (b - a) / 2);
                return JS_NewString(ctx, buf);
            }
        }
        return JS_NewString(ctx, web_control_value(J_of(ctx)->d, n));
    }
    const char *v = dom_attr(n, "value");
    return JS_NewString(ctx, v ? v : "");
}

static JSValue n_set_value(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    STR(v, 1);
    js_t *J = J_of(ctx);
    if (n->tag == T_select) {
        // the option with that value
        int i = 0, found = -1;
        for (web_node_t *o = n->first; o; o = dom_next(o, n)) {
            if (o->type != N_ELEM || o->tag != T_option) continue;
            const char *ov = dom_attr(o, "value");
            char t[256];
            if (!ov) { dom_text_content(o, t, sizeof(t)); ov = t; }
            if (!strcmp(ov, v)) { found = i; break; }
            i++;
        }
        n->selected = (int16_t)found;
        dom_restyle(J->d, n);
    } else if (n->tag == T_input || n->tag == T_textarea) {
        if (!n->value || strcmp(n->value, v)) {
            web_control_set(J->d, n, v);
            const char *t = dom_attr(n, "type");
            // what a text field or a slider shows is drawn from its value; a button's sizes it
            if (dom_text_field(n) || (t && web_strieq(t, "range"))) dom_restyle_paint(J->d, n); else dom_restyle(J->d, n);
        }
    } else if (n->type == N_ELEM) {
        dom_set_attr(J->d, n, "value", v);
        dom_restyle(J->d, n);
    }
    FREE(v);
    return JS_UNDEFINED;
}

static int checked_now(const web_node_t *n) { return n->checked >= 0 ? n->checked : dom_attr(n, "checked") != NULL; }

static JSValue n_checked(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    if (n->tag == T_option) {
        web_node_t *sel = n->parent;
        while (sel && sel->tag != T_select) sel = sel->parent;
        if (sel && sel->selected >= 0) {
            int i = 0;
            for (web_node_t *o = sel->first; o; o = dom_next(o, sel)) if (o->type == N_ELEM && o->tag == T_option) { if (o == n) return JS_NewBool(ctx, i == sel->selected); i++; }
        }
        return JS_NewBool(ctx, dom_attr(n, "selected") != NULL);
    }
    return JS_NewBool(ctx, checked_now(n));
}

static JSValue n_set_checked(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    int on = JS_ToBool(ctx, argv[1]);
    js_t *J = J_of(ctx);
    if (checked_now(n) == on) { n->checked = on; return JS_UNDEFINED; }
    const char *t = dom_attr(n, "type");
    if (on && t && web_strieq(t, "radio")) web_control_click(J->d, n);    // and the others of its group off
    else n->checked = on;
    dom_restyle_paint(J->d, n);
    return JS_UNDEFINED;
}

static JSValue n_sel_index(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    char buf[4];
    return JS_NewInt32(ctx, n->tag == T_select ? web_select_options(J_of(ctx)->d, n, buf, sizeof(buf)) : -1);
}

static JSValue n_set_sel_index(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    int i;
    if (to_int(ctx, &i, argv[1])) return JS_EXCEPTION;
    if (n->tag == T_select) { n->selected = (int16_t)i; dom_restyle(J_of(ctx)->d, n); }
    return JS_UNDEFINED;
}

// where an element is: [x, y, w, h] in the page (laid out first, if something changed), or null
static JSValue n_rect(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    js_t *J = J_of(ctx);
    layout_now(J->d);
    int x, y, w, h;
    if (n == J->d->root || n == J->d->html || n == J->d->body) { x = 0; y = 0; w = J->d->doc_w > J->d->lay_w ? J->d->doc_w : J->d->lay_w; h = J->d->doc_h; }
    else if (!web_rect(J->d, n, &x, &y, &w, &h)) return JS_NULL;
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewInt32(ctx, x));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewInt32(ctx, y));
    JS_SetPropertyUint32(ctx, a, 2, JS_NewInt32(ctx, w));
    JS_SetPropertyUint32(ctx, a, 3, JS_NewInt32(ctx, h));
    return a;
}

// the view: [scrollX, scrollY, width, height, page width, page height]
static JSValue n_view(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    web_doc_t *d = J->d;
    JSValue a = JS_NewArray(ctx);
    int v[6] = {d->view_x, d->view_y, d->lay_w ? d->lay_w : 800, d->lay_h ? d->lay_h : 600, d->doc_w, d->doc_h};
    for (int i = 0; i < 6; i++) JS_SetPropertyUint32(ctx, a, i, JS_NewInt32(ctx, v[i]));
    return a;
}

static JSValue n_scroll_to(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    int x, y;
    if (to_int(ctx, &x, argv[0]) || to_int(ctx, &y, argv[1])) return JS_EXCEPTION;
    J->scroll_x = x; J->scroll_y = y; J->scroll_on = 1;
    J->d->view_x = x; J->d->view_y = y;
    return JS_UNDEFINED;
}

// a scroll box: [scrollLeft, scrollTop, scrollWidth, scrollHeight, clientWidth, clientHeight], or null
static JSValue n_scroll(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    js_t *J = J_of(ctx);
    layout_now(J->d);
    if (n->type != N_ELEM || !(n->lflags & LF_SCROLL) || !n->st) return JS_NULL;
    const float *b = n->st->border_w;
    int v[6] = {(int)n->sx, (int)n->sy, (int)(n->scw - b[1] - b[3] + 0.5f), (int)(n->sch - b[0] - b[2] + 0.5f),
                (int)(n->w - b[1] - b[3] + 0.5f), (int)(n->h - b[0] - b[2] + 0.5f)};
    JSValue a = JS_NewArray(ctx);
    for (int i = 0; i < 6; i++) JS_SetPropertyUint32(ctx, a, i, JS_NewInt32(ctx, v[i]));
    return a;
}

static JSValue n_set_scroll(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    double x, y;
    if (JS_ToFloat64(ctx, &x, argv[1]) || JS_ToFloat64(ctx, &y, argv[2])) return JS_EXCEPTION;
    js_t *J = J_of(ctx);
    layout_now(J->d);
    if (n->type != N_ELEM || !(n->lflags & LF_SCROLL)) return JS_UNDEFINED;
    float xm = n->scw - n->w, ym = n->sch - n->h;
    float nx = x > xm ? xm : (float)x, ny = y > ym ? ym : (float)y;
    if (nx < 0 || nx != nx) nx = 0;
    if (ny < 0 || ny != ny) ny = 0;
    if (nx != n->sx || ny != n->sy) { dmg_node(J->d, n); n->sx = nx; n->sy = ny; J->d->changed = 1; }
    return JS_UNDEFINED;
}

// scrollIntoView, in the scroll boxes the element is in (the page itself is the prelude's)
static JSValue n_into_view(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    int block;
    if (to_int(ctx, &block, argv[1])) return JS_EXCEPTION;
    js_t *J = J_of(ctx);
    layout_now(J->d);
    dom_scroll_into_view(J->d, n, block);
    dmg_all(J->d);
    J->d->changed = 1;
    return JS_UNDEFINED;
}

static JSValue n_focus(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    if (argc < 1 || JS_IsNull(argv[0]) || JS_IsUndefined(argv[0])) {
        if (J->d->focus) { dom_focus(J->d, NULL); J->d->changed = 1; }
        return JS_UNDEFINED;
    }
    NODE(n, 0);
    if (J->d->focus != n) { dom_focus(J->d, n); J->d->changed = 1; }
    return JS_UNDEFINED;
}

static JSValue n_active(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    return wrap(J, J->d->focus ? J->d->focus : J->d->body);
}

static JSValue n_clone(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    js_t *J = J_of(ctx);
    web_node_t *c = dom_clone(J->d, n, JS_ToBool(ctx, argv[1]));
    return c ? wrap(J, c) : JS_ThrowOutOfMemory(ctx);
}

static JSValue n_contains(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(a, 0);
    web_node_t *b = node_of(ctx, argv[1]);
    return JS_NewBool(ctx, b && dom_is_ancestor(a, b));
}

static JSValue n_title(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        STR(t, 0);
        snprintf(J->d->title, sizeof(J->d->title), "%s", t);
        J->d->changed = 1;
        FREE(t);
    }
    return JS_NewString(ctx, J->d->title);
}

static JSValue n_computed(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    NODE(n, 0);
    STR(prop, 1);
    js_t *J = J_of(ctx);
    char buf[256];
    buf[0] = 0;
    if (n->type == N_ELEM && dom_is_ancestor(J->d->root, n)) {
        if (!strcmp(prop, "width") || !strcmp(prop, "height")) layout_now(J->d);     // else no layout needed
        css_computed(J->d, n, prop, buf, sizeof(buf));
    }
    FREE(prop);
    return JS_NewString(ctx, buf);
}

// an address relative to the page made whole
static JSValue n_resolve(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    STR(u, 0);
    js_t *J = J_of(ctx);
    char out[1024];
    if (web_strnieq(u, "javascript:", 11)) snprintf(out, sizeof(out), "%s", u);
    else url_resolve(J->d->base ? J->d->base : J->d->url, u, out, sizeof(out));
    FREE(u);
    return JS_NewString(ctx, out);
}

static JSValue n_url(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    return JS_NewString(ctx, J_of(ctx)->d->url);
}

static char *dup_str(JSContext *ctx, JSValueConst v, int *len)
{
    size_t n;
    const char *s = JS_ToCStringLen(ctx, &n, v);
    if (!s) return NULL;
    char *c = malloc(n + 1);
    if (c) { memcpy(c, s, n); c[n] = 0; }
    if (len) *len = (int)n;
    JS_FreeCString(ctx, s);
    return c;
}

// a request for fetch() and XMLHttpRequest: (method, url, headers, body) -> its id; the answer comes
// through the prelude's fetchDone
static JSValue n_request(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    web_doc_t *d = J->d;
    STR(u, 1);
    char abs_[1024];
    url_resolve(d->base ? d->base : d->url, u, abs_, sizeof(abs_));
    FREE(u);
    int id = web_res_new(d, abs_[0] ? abs_ : "about:blank", WEB_RES_FETCH);
    if (id < 0) return JS_ThrowOutOfMemory(ctx);
    res_t *r = &d->res[id];
    r->method = dup_str(ctx, argv[0], NULL);
    r->headers = dup_str(ctx, argv[2], NULL);
    r->body = JS_IsNull(argv[3]) || JS_IsUndefined(argv[3]) ? NULL : dup_str(ctx, argv[3], &r->body_len);
    return JS_NewInt32(ctx, id);
}

// the page a script wants: (url, method, body)
static JSValue n_navigate(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    STR(u, 0);
    url_resolve(J->d->base ? J->d->base : J->d->url, u, J->nav, sizeof(J->nav));
    FREE(u);
    free(J->nav_body);
    J->nav_body = NULL;
    J->nav_body_len = 0;
    if (argc > 2 && !JS_IsNull(argv[2]) && !JS_IsUndefined(argv[2])) J->nav_body = dup_str(ctx, argv[2], &J->nav_body_len);
    J->nav_on = J->nav[0] != 0;
    return JS_UNDEFINED;
}

// localStorage: one file per site, a JSON object
static void storage_path(web_doc_t *d, char *out, int size)
{
    const char *u = d->url, *p = strstr(u, "://");
    char site[96];
    int k = 0;
    for (p = p ? p + 3 : u; *p && *p != '/' && k < (int)sizeof(site) - 1; p++) site[k++] = (*p == ':' || *p == '\\') ? '_' : *p;
    site[k] = 0;
    if (!k) snprintf(site, sizeof(site), "local");
    snprintf(out, size, "%s/%s.json", s_host.storage_dir, site);
}

// the site's stored text (allocated), or NULL. Not on the scripts' stack (see on_stack)
static char *store_read(web_doc_t *d, int *len)
{
    *len = 0;
    if (!s_host.storage_dir) return NULL;
    char path[256];
    storage_path(d, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = n > 0 && n < 1024 * 1024 ? malloc(n + 1) : NULL;
    if (b) { n = fread(b, 1, n, f); b[n] = 0; *len = (int)n; }
    fclose(f);
    return b;
}

static void store_flush(web_doc_t *d)
{
    js_t *J = d ? d->js : NULL;
    if (!J || !J->store_dirty || !s_host.storage_dir) return;
    J->store_dirty = 0;
    char path[256];
#ifdef _WIN32
    mkdir(s_host.storage_dir);
#else
    mkdir(s_host.storage_dir, 0777);
#endif
    storage_path(d, path, sizeof(path));
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(J->store ? J->store : "", 1, J->store_len, f); fclose(f); }
}

static JSValue n_store_load(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    return J->store ? JS_NewStringLen(ctx, J->store, J->store_len) : JS_NULL;
}

static JSValue n_store_save(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    if (!s_host.storage_dir) return JS_UNDEFINED;
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s) return JS_EXCEPTION;
    char *b = malloc(len + 1);
    if (b) {
        memcpy(b, s, len + 1);
        free(J->store);
        J->store = b;
        J->store_len = (int)len;
        J->store_dirty = 1;
    }
    FREE(s);
    return JS_UNDEFINED;
}

static JSValue n_log(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    STR(s, 0);
    char m[512];
    snprintf(m, sizeof(m), "[js] %s\n", s);
    host_log(m);
    FREE(s);
    return JS_UNDEFINED;
}

// alert (0), confirm (1), prompt (2): (kind, text, default)
static JSValue n_dialog(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    int kind;
    if (to_int(ctx, &kind, argv[0])) return JS_EXCEPTION;
    STR(text, 1);
    char buf[512] = "";
    if (kind == 2 && argc > 2 && !JS_IsUndefined(argv[2])) {
        const char *def = JS_ToCString(ctx, argv[2]);
        if (def) { snprintf(buf, sizeof(buf), "%s", def); JS_FreeCString(ctx, def); }
    }
    int ok = s_host.dialog ? s_host.dialog(kind, text, buf, sizeof(buf)) : 0;
    FREE(text);
    js_t *J = J_of(ctx);
    J->deadline = now_ms() + RUN_LIMIT_MS;     // the time the dialog was open does not count
    if (kind == 1) return JS_NewBool(ctx, ok);
    if (kind == 2) return ok ? JS_NewString(ctx, buf) : JS_NULL;
    return JS_UNDEFINED;
}

static JSValue n_now(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    return JS_NewFloat64(ctx, (double)now_ms());
}

static JSValue n_current(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    return wrap(J, J->current);
}

static JSValue n_doc(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    int which;
    if (to_int(ctx, &which, argv[0])) return JS_EXCEPTION;
    web_doc_t *d = J->d;
    return wrap(J, which == 0 ? d->root : which == 1 ? d->html : which == 2 ? d->head : d->body);
}

// the prototypes of the node objects: document, element, text, comment
static JSValue n_protos(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    js_t *J = J_of(ctx);
    for (int i = 0; i < 4; i++) {
        JS_FreeValue(ctx, J->protos[i]);
        J->protos[i] = JS_GetPropertyUint32(ctx, argv[0], i);
    }
    return JS_UNDEFINED;
}

// a <style> element's text changed, or one came or went: the page's style sheets again
static JSValue n_restyle(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    web_doc_t *d = J_of(ctx)->d;
    dom_styles(d);
    dom_changed(d);
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry s_fns[] = {
    JS_CFUNC_DEF("type", 1, n_type), JS_CFUNC_DEF("name", 1, n_name), JS_CFUNC_DEF("rel", 2, n_rel),
    JS_CFUNC_DEF("kids", 2, n_kids), JS_CFUNC_DEF("attr", 2, n_attr), JS_CFUNC_DEF("setAttr", 3, n_set_attr),
    JS_CFUNC_DEF("delAttr", 2, n_del_attr), JS_CFUNC_DEF("attrs", 1, n_attrs), JS_CFUNC_DEF("text", 1, n_text),
    JS_CFUNC_DEF("setText", 2, n_set_text), JS_CFUNC_DEF("create", 2, n_create), JS_CFUNC_DEF("insert", 3, n_insert),
    JS_CFUNC_DEF("remove", 1, n_remove), JS_CFUNC_DEF("html", 2, n_html), JS_CFUNC_DEF("setHtml", 2, n_set_html),
    JS_CFUNC_DEF("adjacent", 3, n_adjacent), JS_CFUNC_DEF("matches", 2, n_matches), JS_CFUNC_DEF("select", 3, n_select),
    JS_CFUNC_DEF("by", 3, n_by), JS_CFUNC_DEF("byId", 1, n_by_id), JS_CFUNC_DEF("value", 1, n_value),
    JS_CFUNC_DEF("setValue", 2, n_set_value), JS_CFUNC_DEF("checked", 1, n_checked),
    JS_CFUNC_DEF("setChecked", 2, n_set_checked), JS_CFUNC_DEF("selIndex", 1, n_sel_index),
    JS_CFUNC_DEF("setSelIndex", 2, n_set_sel_index), JS_CFUNC_DEF("rect", 1, n_rect), JS_CFUNC_DEF("view", 0, n_view),
    JS_CFUNC_DEF("scrollTo", 2, n_scroll_to), JS_CFUNC_DEF("focus", 1, n_focus), JS_CFUNC_DEF("active", 0, n_active),
    JS_CFUNC_DEF("clone", 2, n_clone), JS_CFUNC_DEF("contains", 2, n_contains), JS_CFUNC_DEF("title", 1, n_title),
    JS_CFUNC_DEF("computed", 2, n_computed), JS_CFUNC_DEF("resolve", 1, n_resolve), JS_CFUNC_DEF("url", 0, n_url),
    JS_CFUNC_DEF("request", 4, n_request), JS_CFUNC_DEF("navigate", 3, n_navigate),
    JS_CFUNC_DEF("storeLoad", 0, n_store_load), JS_CFUNC_DEF("storeSave", 1, n_store_save),
    JS_CFUNC_DEF("log", 1, n_log), JS_CFUNC_DEF("dialog", 3, n_dialog), JS_CFUNC_DEF("now", 0, n_now),
    JS_CFUNC_DEF("current", 0, n_current), JS_CFUNC_DEF("doc", 1, n_doc), JS_CFUNC_DEF("restyle", 0, n_restyle),
    JS_CFUNC_DEF("protos", 1, n_protos), JS_CFUNC_DEF("scroll", 1, n_scroll), JS_CFUNC_DEF("setScroll", 3, n_set_scroll),
    JS_CFUNC_DEF("intoView", 2, n_into_view),
};

// ================================================================ calling the prelude

// hooks.name(args...): the result (freed by the caller), or JS_EXCEPTION (reported)
static JSValue hook(js_t *J, const char *name, int argc, JSValueConst *argv)
{
    JSContext *ctx = J->ctx;
    JSValue f = JS_GetPropertyStr(ctx, J->hooks, name);
    enter(J);
    JSValue r = JS_Call(ctx, f, J->hooks, argc, argv);
    leave(J);
    JS_FreeValue(ctx, f);
    if (JS_IsException(r)) report(J, name);
    if (!J->depth) run_jobs(J);
    return r;
}

// sends an event to a node: 1 if a script cancelled it
static int dispatch(js_t *J, web_node_t *n, const char *type, const char *extra)
{
    if (!J || J->failed || !n) return 0;
    JSContext *ctx = J->ctx;
    JSValue args[3] = {wrap(J, n), JS_NewString(ctx, type), extra ? JS_NewString(ctx, extra) : JS_UNDEFINED};
    JSValue r = hook(J, "dispatch", 3, args);
    int prevented = JS_ToBool(ctx, r) > 0;
    JS_FreeValue(ctx, r);
    for (int i = 0; i < 3; i++) JS_FreeValue(ctx, args[i]);
    return prevented;
}

// ================================================================ the document's scripts

static void js_start(web_doc_t *d)
{
    js_t *J = calloc(1, sizeof(js_t));
    if (!J) return;
    d->js = J;
    J->d = d;
    J->failed = 1;
    for (int i = 0; i < 4; i++) J->protos[i] = JS_UNDEFINED;
    J->hooks = JS_UNDEFINED;
    J->rt = JS_NewRuntime2(&s_mf, NULL);
    if (!J->rt) return;
    JS_SetMemoryLimit(J->rt, MEM_LIMIT);
    JS_SetGCThreshold(J->rt, 1024 * 1024);
    JS_SetMaxStackSize(J->rt, stack_limit());
    JS_SetInterruptHandler(J->rt, interrupt, J);
    if (!s_node_class) JS_NewClassID(&s_node_class);
    JSClassDef cd = {"Node", NULL, NULL, NULL, NULL};
    JS_NewClass(J->rt, s_node_class, &cd);
    J->ctx = JS_NewContext(J->rt);
    if (!J->ctx) return;
    JS_SetContextOpaque(J->ctx, J);
    JSContext *ctx = J->ctx;
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue n = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, n, s_fns, sizeof(s_fns) / sizeof(s_fns[0]));
    JS_SetPropertyStr(ctx, g, "$n", n);
    JS_FreeValue(ctx, g);
    // the prelude gives back its hooks and the prototypes of the node objects
    J->deadline = now_ms() + RUN_LIMIT_MS;
    uint32_t t0 = now_ms();
    JSValue r = JS_Eval(ctx, web_prelude, web_prelude_end - web_prelude, "prelude.js", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(r)) { report(J, "prelude"); return; }
    J->hooks = r;
    J->failed = 0;
    char m[80];
    snprintf(m, sizeof(m), "[js] ready in %u ms\n", (unsigned)(now_ms() - t0));
    host_log(m);
}

static int script_type_ok(web_node_t *s)
{
    const char *t = dom_attr(s, "type");
    if (!t || !*t) return 1;
    return web_strieq(t, "text/javascript") || web_strieq(t, "application/javascript") || web_strieq(t, "text/ecmascript") ||
           web_strieq(t, "application/ecmascript") || web_strieq(t, "module");
}

static void queue_script(js_t *J, web_node_t *s)
{
    if (s->jsf & (JSF_RUN | JSF_QUEUED)) return;
    if (!script_type_ok(s) || J->nqueue == QUEUE_MAX) { s->jsf |= JSF_RUN; return; }
    // after the page's first round, the ones that are done make room
    if (J->qpos == J->nqueue) J->qpos = J->nqueue = 0;
    s->jsf |= JSF_QUEUED;
    int res = -1;
    const char *src = dom_attr(s, "src");
    if (src && *src) {
        char u[1024];
        url_resolve(J->d->base ? J->d->base : J->d->url, src, u, sizeof(u));
        res = u[0] ? web_res_new(J->d, u, WEB_RES_SCRIPT) : -2;
    }
    J->queue[J->nqueue] = s;
    J->qres[J->nqueue++] = res;
}

static void js_doc_loaded_now(web_doc_t *d, char *store, int store_len)
{
    js_start(d);
    js_t *J = d->js;
    if (J) { J->store = store; J->store_len = store_len; } else free(store);
    if (!J || J->failed) return;
    for (web_node_t *n = d->root; n; n = dom_next(n, d->root))
        if (n->type == N_ELEM && n->tag == T_script) queue_script(J, n);
}

void js_script_inserted(web_doc_t *d, web_node_t *n)
{
    if (d->js && !d->js->failed) queue_script(d->js, n);
}

void js_resource_done(web_doc_t *d, int id) { (void)d; (void)id; }   // web_run picks it up

static void js_doc_free_now(web_doc_t *d)
{
    js_t *J = d->js;
    if (!J) return;
    d->js = NULL;
    free(J->store);
    if (J->ctx) {
        for (int i = 0; i < J->nwrapped; i++) {
            web_node_t *n = J->wrapped[i];
            JSValue v = JS_MKPTR(JS_TAG_OBJECT, n->js);
            n->js = NULL;
            JS_FreeValue(J->ctx, v);
        }
        for (int i = 0; i < 4; i++) JS_FreeValue(J->ctx, J->protos[i]);
        JS_FreeValue(J->ctx, J->hooks);
        JS_FreeContext(J->ctx);
    }
    if (J->rt) JS_FreeRuntime(J->rt);
    free(J->wrapped);
    free(J->nav_body);
    free(J);
}

static void run_script(js_t *J, web_node_t *s, const char *text, int len, const char *name)
{
    J->current = s;
    enter(J);
    int module = web_strieq(dom_attr(s, "type") ? dom_attr(s, "type") : "", "module");
    JSValue r = JS_Eval(J->ctx, text, len, name, module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL);
    leave(J);
    if (JS_IsException(r)) report(J, name);
    JS_FreeValue(J->ctx, r);
    J->current = NULL;
    run_jobs(J);
}

static int res_pending(web_doc_t *d)
{
    for (int i = 0; i < d->nres; i++)
        if (d->res[i].kind != WEB_RES_FETCH && (d->res[i].state == RS_WAIT || d->res[i].state == RS_ASKED)) return 1;
    return 0;
}

static int web_run_now(web_doc_t *d)
{
    js_t *J = d ? d->js : NULL;
    if (!J || J->failed || J->depth) return -1;
    // the page's scripts, in order: one whose file has not come yet holds the ones after it
    while (J->qpos < J->nqueue) {
        web_node_t *s = J->queue[J->qpos];
        int res = J->qres[J->qpos];
        if (res >= 0) {
            res_t *r = &d->res[res];
            if (r->state == RS_WAIT || r->state == RS_ASKED) break;
            if (r->text) {
                const char *nm = strrchr(r->url, '/');
                run_script(J, s, r->text, r->len, nm ? nm + 1 : r->url);
                free(r->text);
                r->text = NULL;
                s->jsf = (s->jsf & ~JSF_QUEUED) | JSF_RUN;
                dispatch(J, s, "load", NULL);      // <script src> has its load event (pages load scripts with it)
            } else {
                char m[600];
                snprintf(m, sizeof(m), "[js] could not load %s\n", r->url);
                host_log(m);
                s->jsf = (s->jsf & ~JSF_QUEUED) | JSF_RUN;
                dispatch(J, s, "error", NULL);
            }
        } else if (res == -1) {
            int len;
            char *t = dom_text_raw(s, &len);
            if (t) { run_script(J, s, t, len, "page"); free(t); }
        }
        s->jsf = (s->jsf & ~JSF_QUEUED) | JSF_RUN;
        J->qpos++;
        if (J->nav_on) return 0;        // the page is going away
    }
    if (J->phase == 0 && J->qpos == J->nqueue) {
        J->phase = 1;
        JSValue a = JS_NewInt32(J->ctx, 1);
        JS_FreeValue(J->ctx, hook(J, "ready", 1, &a));
    }
    if (J->phase == 1 && !res_pending(d)) {
        J->phase = 2;
        JSValue a = JS_NewInt32(J->ctx, 2);
        JS_FreeValue(J->ctx, hook(J, "ready", 1, &a));
    }
    JSValue now = JS_NewFloat64(J->ctx, (double)now_ms());
    JSValue r = hook(J, "timers", 1, &now);
    int next = -1;
    if (!JS_IsException(r)) to_int(J->ctx, &next, r);
    JS_FreeValue(J->ctx, r);
    if (J->qpos < J->nqueue) next = next < 0 || next > 30 ? 30 : next;   // waiting for a script's file
    return next;
}

static void web_eval_now(web_doc_t *d, const char *code)
{
    js_t *J = d ? d->js : NULL;
    if (!J || J->failed) return;
    run_script(J, NULL, code, (int)strlen(code), "javascript:");
}

int web_changed(web_doc_t *d)
{
    if (!d || !d->changed) return 0;
    d->changed = 0;
    return 1;
}

void web_set_view(web_doc_t *d, int sx, int sy) { if (d) { d->view_x = sx; d->view_y = sy; } }

int web_scroll_request(web_doc_t *d, int *x, int *y)
{
    js_t *J = d ? d->js : NULL;
    if (!J || !J->scroll_on) return 0;
    J->scroll_on = 0;
    *x = J->scroll_x;
    *y = J->scroll_y;
    return 1;
}

int web_navigation(web_doc_t *d, char *url, int size, char **body, int *body_len)
{
    js_t *J = d ? d->js : NULL;
    if (!J || !J->nav_on) return 0;
    J->nav_on = 0;
    snprintf(url, size, "%s", J->nav);
    *body = J->nav_body;
    *body_len = J->nav_body_len;
    J->nav_body = NULL;
    return 1;
}

int web_js_mem(web_doc_t *d)
{
    js_t *J = d ? d->js : NULL;
    if (!J || !J->rt) return 0;
    JSMemoryUsage u;
    JS_ComputeMemoryUsage(J->rt, &u);
    return (int)u.malloc_size;
}

// ================================================================ the user's actions

// a checkbox or radio button clicked: it changes first, and back if a script cancels the click
static int toggle_click(js_t *J, web_node_t *ctl, web_node_t *target)
{
    web_doc_t *d = J->d;
    // the whole group's state, to put it back
    int8_t was = ctl->checked;
    int was_on = checked_now(ctl);
    web_node_t *prev_on = NULL;
    const char *t = dom_attr(ctl, "type");
    int radio = t && web_strieq(t, "radio");
    if (radio) {
        const char *name = dom_attr(ctl, "name");
        if (name) for (web_node_t *x = d->root; x; x = dom_next(x, d->root))
            if (x != ctl && x->tag == T_input && checked_now(x) && dom_attr(x, "name") && !strcmp(dom_attr(x, "name"), name)) { prev_on = x; break; }
        if (was_on) return dispatch(J, target, "click", NULL);     // a radio button that is on stays on
    }
    web_control_click(d, ctl);
    if (dispatch(J, target, "click", NULL)) {
        ctl->checked = was;
        if (prev_on) prev_on->checked = 1;
        dom_restyle(d, ctl);
        if (prev_on) dom_restyle(d, prev_on);
        return 1;
    }
    dispatch(J, ctl, "input", NULL);
    dispatch(J, ctl, "change", NULL);
    return 0;
}

static int web_click_now(web_doc_t *d, web_node_t *n)
{
    js_t *J = d ? d->js : NULL;
    while (n && n->type != N_ELEM) n = n->parent;
    if (!J || J->failed || !n) return 0;
    web_node_t *ctl = NULL;
    int k = web_control(d, n, &ctl);
    int toggle = k == WEB_CTL_CHECK || k == WEB_CTL_RADIO;
    int own = ctl && dom_is_ancestor(ctl, n);      // the click is on the control itself
    if (toggle && own) return toggle_click(J, ctl, n) ? 1 : 2;
    if (dispatch(J, n, "click", NULL)) return 1;
    if (ctl && !own) {                               // a label: its control gets a click of its own
        if (toggle) return toggle_click(J, ctl, ctl) ? 1 : 2;
        if (dispatch(J, ctl, "click", NULL)) return 1;
    }
    return 0;
}

static void web_input_event_now(web_doc_t *d, web_node_t *ctl)
{
    js_t *J = d ? d->js : NULL;
    if (!J || J->failed || !ctl) return;
    dispatch(J, ctl, "input", NULL);
    dispatch(J, ctl, "change", NULL);
}

static int web_submit_event_now(web_doc_t *d, web_node_t *ctl)
{
    js_t *J = d ? d->js : NULL;
    if (!J || J->failed || !ctl) return 0;
    web_node_t *form = NULL;
    const char *f = dom_attr(ctl, "form");
    if (f) form = web_by_id(d, f);
    for (web_node_t *p = ctl; p && !form; p = p->parent) if (p->type == N_ELEM && p->tag == T_form) form = p;
    return form ? dispatch(J, form, "submit", NULL) : 0;
}

static int web_key_event_now(web_doc_t *d, int down, const char *key, int code, int mods)
{
    js_t *J = d ? d->js : NULL;
    if (!J || J->failed) return 0;
    char extra[64];
    snprintf(extra, sizeof(extra), "%d,%d,%s", code, mods, key);
    return dispatch(J, d->focus ? d->focus : d->body, down ? "keydown" : "keyup", extra);
}

// ================================================================ requests

void web_request_info(web_doc_t *d, int id, const char **method, const char **headers, const char **body, int *len)
{
    static const char *empty = "";
    *method = "GET"; *headers = empty; *body = empty; *len = 0;
    if (!d || id < 0 || id >= d->nres) return;
    res_t *r = &d->res[id];
    if (r->method && *r->method) *method = r->method;
    if (r->headers) *headers = r->headers;
    if (r->body) { *body = r->body; *len = r->body_len; }
}

static void web_resource_answer_now(web_doc_t *d, int id, int status, const char *type, const char *headers, const char *body, int len)
{
    if (!d || id < 0 || id >= d->nres) return;
    res_t *r = &d->res[id];
    r->state = status > 0 ? RS_DONE : RS_FAILED;
    free(r->method); free(r->headers); free(r->body);
    r->method = r->headers = r->body = NULL;
    js_t *J = d->js;
    if (!J || J->failed) return;
    JSContext *ctx = J->ctx;
    JSValue a[5] = {JS_NewInt32(ctx, id), JS_NewInt32(ctx, status), JS_NewString(ctx, type ? type : ""),
                    JS_NewString(ctx, headers ? headers : ""), body ? JS_NewStringLen(ctx, body, len) : JS_NewString(ctx, "")};
    JS_FreeValue(ctx, hook(J, "fetchDone", 5, a));
    for (int i = 0; i < 5; i++) JS_FreeValue(ctx, a[i]);
}

// ================================================================ the scripts' stack

// Everything that runs scripts goes through hop: on the host's bigger stack (on_stack) when it has one.
// QuickJS measures its stack from where it is when it is entered (JS_UpdateStackTop). Files are read
// and written outside (store_read, store_flush): the host's stack may be one that cannot use them.
typedef struct { void (*fn)(void *); void *arg; web_doc_t *d; } hop_t;
static int s_hopped, s_hop_failed;

static int stack_limit(void) { return s_hop_failed || !s_host.stack_size ? 20 * 1024 : s_host.stack_size; }

static void hop_in(void *p)
{
    hop_t *h = p;
    s_hopped = 1;
    if (h->d && h->d->js && h->d->js->rt) JS_UpdateStackTop(h->d->js->rt);
    h->fn(h->arg);
    s_hopped = 0;
}

static void hop(web_doc_t *d, void (*fn)(void *), void *arg)
{
    if (s_hopped) { fn(arg); return; }      // already there (an event sent from a script's dialog...)
    hop_t h = {fn, arg, d};
    if (!s_host.on_stack || s_host.on_stack(hop_in, &h)) {
        // no bigger stack: the caller's, with the small limit
        s_hop_failed = s_host.on_stack != NULL;
        if (d && d->js && d->js->rt) JS_SetMaxStackSize(d->js->rt, stack_limit());
        hop_in(&h);
    }
    store_flush(d);
}

typedef struct { web_doc_t *d; web_node_t *n; const char *s1, *s2, *s3; int i1, i2, i3, i4; char *p; int r; } call_t;

static void c_loaded(void *a) { call_t *c = a; js_doc_loaded_now(c->d, c->p, c->i1); }
void js_doc_loaded(web_doc_t *d)
{
    call_t c = {.d = d};
    c.p = store_read(d, &c.i1);
    hop(d, c_loaded, &c);
}

static void c_free(void *a) { call_t *c = a; js_doc_free_now(c->d); }
void js_doc_free(web_doc_t *d)
{
    if (!d->js) return;
    store_flush(d);
    call_t c = {.d = d};
    hop(d, c_free, &c);
}

static void c_run(void *a) { call_t *c = a; c->r = web_run_now(c->d); }
int web_run(web_doc_t *d)
{
    if (!d || !d->js) return -1;
    call_t c = {.d = d};
    hop(d, c_run, &c);
    return c.r;
}

static void c_eval(void *a) { call_t *c = a; web_eval_now(c->d, c->s1); }
void web_eval(web_doc_t *d, const char *code)
{
    if (!d || !d->js) return;
    call_t c = {.d = d, .s1 = code};
    hop(d, c_eval, &c);
}

static void c_click(void *a) { call_t *c = a; c->r = web_click_now(c->d, c->n); }
int web_click(web_doc_t *d, web_node_t *n)
{
    if (!d || !d->js) return 0;
    call_t c = {.d = d, .n = n};
    hop(d, c_click, &c);
    return c.r;
}

static void c_input(void *a) { call_t *c = a; web_input_event_now(c->d, c->n); }
void web_input_event(web_doc_t *d, web_node_t *ctl)
{
    if (!d || !d->js) return;
    call_t c = {.d = d, .n = ctl};
    hop(d, c_input, &c);
}

static void c_submit(void *a) { call_t *c = a; c->r = web_submit_event_now(c->d, c->n); }
int web_submit_event(web_doc_t *d, web_node_t *ctl)
{
    if (!d || !d->js) return 0;
    call_t c = {.d = d, .n = ctl};
    hop(d, c_submit, &c);
    return c.r;
}

static void c_key(void *a) { call_t *c = a; c->r = web_key_event_now(c->d, c->i1, c->s1, c->i2, c->i3); }
int web_key_event(web_doc_t *d, int down, const char *key, int code, int mods)
{
    if (!d || !d->js) return 0;
    call_t c = {.d = d, .i1 = down, .s1 = key, .i2 = code, .i3 = mods};
    hop(d, c_key, &c);
    return c.r;
}

static void c_event(void *a) { call_t *c = a; js_t *J = c->d->js; c->r = J && !J->failed ? dispatch(J, c->n, c->s1, c->s2) : 0; }
int js_event(web_doc_t *d, web_node_t *n, const char *type, const char *extra)
{
    if (!d || !d->js || !n) return 0;
    while (n && n->type != N_ELEM && n->type != N_DOC) n = n->parent;
    if (!n) return 0;
    call_t c = {.d = d, .n = n, .s1 = type, .s2 = extra};
    hop(d, c_event, &c);
    return c.r;
}

static void c_answer(void *a) { call_t *c = a; web_resource_answer_now(c->d, c->i1, c->i2, c->s1, c->s2, c->s3, c->i3); }
void web_resource_answer(web_doc_t *d, int id, int status, const char *type, const char *headers, const char *body, int len)
{
    call_t c = {.d = d, .i1 = id, .i2 = status, .s1 = type, .s2 = headers, .s3 = body, .i3 = len};
    hop(d, c_answer, &c);
}
