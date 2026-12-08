/*
 * Duktape API on QuickJS-ng (CykOS port of NetSurf).
 *
 * NetSurf's bindings talk to the engine through a Duktape-style value
 * stack. Each duk_context (a "thread") keeps an array of QuickJS values; a
 * C function called from JavaScript sees its arguments as indices 0..n-1 of
 * a new activation on that stack, exactly as in Duktape.
 *
 * Mapping:
 *  - heap   -> JSRuntime, plus a JSContext for the heap's own thread;
 *  - thread -> a JSContext of its own (its own global object and built-ins).
 *    NetSurf makes one thread per document and installs the Window object
 *    as its global with duk_set_global_object(): the Window's properties
 *    and prototype are moved onto the realm's global object;
 *  - hidden properties (keys starting with 0xFF) -> QuickJS private
 *    symbols, invisible to scripts, looked up along the prototype chain as
 *    in Duktape;
 *  - pointers -> numbers;
 *  - C functions -> objects of a callable class (dukfunc), so the C
 *    pointer can be read back for finalizers;
 *  - finalizers -> objects made by duk_push_object() belong to the class
 *    dukobj, whose QuickJS finalizer calls the Duktape finalizer found on
 *    the object or its prototypes (cached when the prototype is set).
 *    QuickJS frees the object's properties before its finalizer runs, so
 *    hidden properties holding pointers (the binding's private data) are
 *    mirrored in the object's opaque data, where the finalizer reads them;
 *  - errors -> duk_error() longjmps to the innermost C entry point (a C
 *    function called from JavaScript, or duk_safe_call), which turns it
 *    into a QuickJS exception or an error result.
 *
 * Promise jobs run whenever the outermost call into JavaScript returns.
 */

#include <math.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quickjs.h"
#include "duktape.h"

/* NetSurf's script time limit (dukky.c). */
extern duk_bool_t dukky_check_timeout(void *udata);

/* Stack of the process's C entry points (single-threaded). */
typedef struct catchpoint {
	jmp_buf jb;
	JSValue value;
	struct catchpoint *prev;
} catchpoint;
static catchpoint *g_catch;

typedef struct {
	JSValue v;
	const char *str;   /* C string of v, valid while the slot holds v */
	size_t len;
	bool owned;        /* str must be freed with JS_FreeCStringRT */
} slot_t;

typedef struct {
	char *name;
	size_t len;
	JSAtom atom;
} hidden_key;

typedef struct duk_heap {
	JSRuntime *rt;
	duk_memory_functions mem;
	duk_fatal_function fatal;
	duk_context *main;      /* the heap's own thread */
	duk_context *fin;       /* runs finalizers (no realm) */
	duk_context *threads;   /* threads made by duk_push_thread */
	hidden_key *keys;
	int nkeys, keycap;
	JSAtom fin_atom;        /* hidden property holding a finalizer */
	int depth;              /* calls into JavaScript in progress */
	bool in_jobs, reaping;
	/* Promises rejected without a handler yet, reported once the job
	 * queue is empty if still unhandled. */
	struct { JSValue promise, reason; } rejected[16];
	int nrejected;
} duk_heap;

#define MIRROR_MAX 4

struct dukobj {
	duk_heap *heap;
	duk_c_function fin;     /* finalizer found on the prototype chain */
	bool disarmed;          /* became the global object: no finalizer */
	int nmirror;
	struct { JSAtom atom; double value; } mirror[MIRROR_MAX];
};

struct dukfunc {
	duk_c_function fn;
	int nargs;
};

struct duk_hthread {
	duk_heap *heap;
	JSContext *jc;          /* NULL for the finalizer thread */
	slot_t *stack;
	int size, top, base;
	JSValue this_val;       /* of the current activation (borrowed) */
	bool ctor_call;
	struct dukobj *zombie;  /* object being finalized, at zombie_slot */
	int zombie_slot;
	duk_c_function global_fin;   /* the Window's finalizer */
	JSValue thread_obj;     /* the object representing it (weak) */
	bool dead;
	duk_context *next;
};

static JSClassID dukobj_class_id, dukfunc_class_id, dukthread_class_id;

/* ---- the value stack ---------------------------------------------------- */

static void fatal(duk_context *c, const char *msg)
{
	fprintf(stderr, "duktape-quickjs: %s\n", msg);
	if (c && c->heap->fatal) c->heap->fatal(c->heap->mem.udata, msg);
	abort();
}

static void ensure(duk_context *c, int n)
{
	if (c->top + n <= c->size) return;
	int ns = c->size ? c->size * 2 : 64;
	while (ns < c->top + n) ns *= 2;
	slot_t *s = realloc(c->stack, (size_t)ns * sizeof(*s));
	if (s == NULL) fatal(c, "out of memory for the value stack");
	c->stack = s;
	c->size = ns;
}

static void push_val(duk_context *c, JSValue v)
{
	ensure(c, 1);
	slot_t *s = &c->stack[c->top++];
	s->v = v;
	s->str = NULL;
	s->len = 0;
	s->owned = false;
}

static void slot_clear_str(duk_context *c, slot_t *s)
{
	if (s->owned) JS_FreeCStringRT(c->heap->rt, s->str);
	s->str = NULL;
	s->owned = false;
}

static void slot_free(duk_context *c, slot_t *s)
{
	slot_clear_str(c, s);
	JS_FreeValueRT(c->heap->rt, s->v);
	s->v = JS_UNDEFINED;
}

static void slot_set(duk_context *c, slot_t *s, JSValue v)
{
	slot_free(c, s);
	s->v = v;
}

static int abs_idx(duk_context *c, int idx)
{
	int a = idx < 0 ? c->top + idx : c->base + idx;
	return (a >= c->base && a < c->top) ? a : -1;
}

static slot_t *get_slot(duk_context *c, int idx)
{
	int a = abs_idx(c, idx);
	return a < 0 ? NULL : &c->stack[a];
}

static JSValue val_at(duk_context *c, int idx)
{
	slot_t *s = get_slot(c, idx);
	return s ? s->v : JS_UNDEFINED;
}

static void set_top_abs(duk_context *c, int a)
{
	while (c->top > a) slot_free(c, &c->stack[--c->top]);
	if (a > c->top) {
		ensure(c, a - c->top);
		while (c->top < a) push_val(c, JS_UNDEFINED);
	}
}

static JSValue dup(duk_context *c, JSValue v)
{
	return JS_DupValueRT(c->heap->rt, v);
}

static void freev(duk_context *c, JSValue v)
{
	JS_FreeValueRT(c->heap->rt, v);
}

static double num_of(JSValue v)
{
	if (JS_VALUE_GET_TAG(v) == JS_TAG_INT) return JS_VALUE_GET_INT(v);
	if (JS_IsNumber(v)) return JS_VALUE_GET_FLOAT64(v);
	return NAN;
}

/* ---- errors -------------------------------------------------------------- */

static JSValue new_error(duk_context *c, int code, const char *msg)
{
	JSContext *jc = c->jc;
	if (jc == NULL) return JS_UNDEFINED;
	switch (code) {
	case DUK_ERR_TYPE_ERROR: JS_ThrowTypeError(jc, "%s", msg); break;
	case DUK_ERR_RANGE_ERROR: JS_ThrowRangeError(jc, "%s", msg); break;
	case DUK_ERR_REFERENCE_ERROR: JS_ThrowReferenceError(jc, "%s", msg); break;
	case DUK_ERR_SYNTAX_ERROR: JS_ThrowSyntaxError(jc, "%s", msg); break;
	default: JS_ThrowPlainError(jc, "%s", msg); break;
	}
	return JS_GetException(jc);
}

static __attribute__((noreturn)) void throw_value(duk_context *c, JSValue v)
{
	if (g_catch == NULL) {
		const char *s = c->jc ? JS_ToCString(c->jc, v) : NULL;
		fprintf(stderr, "duktape-quickjs: uncaught error outside a protected call: %s\n", s ? s : "?");
		fatal(c, "uncaught error");
	}
	g_catch->value = v;
	longjmp(g_catch->jb, 1);
}

static __attribute__((noreturn)) void throw_pending(duk_context *c)
{
	throw_value(c, JS_GetException(c->jc));
}

static __attribute__((noreturn)) void throw_error(duk_context *c, int code, const char *msg)
{
	throw_value(c, new_error(c, code, msg));
}

static slot_t *req_slot(duk_context *c, int idx)
{
	slot_t *s = get_slot(c, idx);
	if (s == NULL) throw_error(c, DUK_ERR_RANGE_ERROR, "invalid stack index");
	return s;
}

static const char *code_message(int code)
{
	switch (code) {
	case DUK_ERR_TYPE_ERROR: return "type error";
	case DUK_ERR_RANGE_ERROR: return "range error";
	case DUK_ERR_REFERENCE_ERROR: return "reference error";
	case DUK_ERR_SYNTAX_ERROR: return "syntax error";
	default: return "error";
	}
}

/* ---- hidden keys ------------------------------------------------------- */

static bool is_hidden(const char *k, size_t len)
{
	return len > 0 && (unsigned char)k[0] == 0xFF;
}

/* The private symbol for hidden key K; JS_ATOM_NULL if unknown and it
 * cannot be made (no realm). The atom is borrowed from the table. */
static JSAtom hidden_atom(duk_heap *h, JSContext *jc, const char *k, size_t len)
{
	for (int i = 0; i < h->nkeys; i++)
		if (h->keys[i].len == len && memcmp(h->keys[i].name, k, len) == 0)
			return h->keys[i].atom;
	if (jc == NULL) return JS_ATOM_NULL;
	if (h->nkeys == h->keycap) {
		int nc = h->keycap ? h->keycap * 2 : 64;
		hidden_key *nk = realloc(h->keys, (size_t)nc * sizeof(*nk));
		if (nk == NULL) return JS_ATOM_NULL;
		h->keys = nk;
		h->keycap = nc;
	}
	char desc[64];
	size_t d = 0;
	for (size_t i = 0; i < len && d + 1 < sizeof(desc); i++)
		if ((unsigned char)k[i] >= 0x20 && (unsigned char)k[i] < 0x7f) desc[d++] = k[i];
	desc[d] = '\0';
	JSValue sym = JS_NewPrivateSymbol(jc, desc);
	JSAtom a = JS_ValueToAtom(jc, sym);
	JS_FreeValue(jc, sym);
	char *name = malloc(len + 1);
	if (name == NULL) return a;
	memcpy(name, k, len);
	name[len] = '\0';
	h->keys[h->nkeys].name = name;
	h->keys[h->nkeys].len = len;
	h->keys[h->nkeys].atom = a;
	h->nkeys++;
	return a;
}

static const hidden_key *hidden_by_atom(duk_heap *h, JSAtom a)
{
	for (int i = 0; i < h->nkeys; i++)
		if (h->keys[i].atom == a) return &h->keys[i];
	return NULL;
}

/* An owned atom for a C string key. */
static JSAtom cstr_atom(duk_context *c, const char *k, size_t len, bool *hidden)
{
	if (is_hidden(k, len)) {
		*hidden = true;
		JSAtom a = hidden_atom(c->heap, c->jc, k, len);
		return a == JS_ATOM_NULL ? a : JS_DupAtom(c->jc, a);
	}
	*hidden = false;
	return JS_NewAtomLen(c->jc, k, len);
}

/* An owned atom for a key value from the stack. */
static JSAtom value_atom(duk_context *c, JSValue key, bool *hidden)
{
	JSAtom a = JS_ValueToAtom(c->jc, key);
	*hidden = JS_IsSymbol(key) && hidden_by_atom(c->heap, a) != NULL;
	return a;
}

/* ---- dukobj: objects with finalizers ------------------------------------- */

static void mirror_set(struct dukobj *o, JSAtom a, JSValue v)
{
	int i;
	for (i = 0; i < o->nmirror; i++)
		if (o->mirror[i].atom == a) break;
	if (!JS_IsNumber(v)) {
		if (i < o->nmirror) o->mirror[i] = o->mirror[--o->nmirror];
		return;
	}
	if (i == o->nmirror) {
		if (o->nmirror == MIRROR_MAX) return;
		o->nmirror++;
	}
	o->mirror[i].atom = a;
	o->mirror[i].value = num_of(v);
}

static void call_finalizer(duk_context *f, duk_c_function fn, JSValue obj, struct dukobj *zombie)
{
	int old_top = f->top, old_base = f->base, old_zs = f->zombie_slot;
	struct dukobj *old_z = f->zombie;
	JSValue old_this = f->this_val;
	catchpoint cp;

	f->base = f->top;
	push_val(f, zombie ? JS_UNDEFINED : dup(f, obj));
	f->zombie = zombie;
	f->zombie_slot = zombie ? f->base : -1;
	f->this_val = JS_UNDEFINED;
	cp.prev = g_catch;
	g_catch = &cp;
	if (setjmp(cp.jb) == 0) {
		fn(f);
		g_catch = cp.prev;
	} else {
		g_catch = cp.prev;
		freev(f, cp.value);
	}
	set_top_abs(f, old_top);
	f->base = old_base;
	f->zombie = old_z;
	f->zombie_slot = old_zs;
	f->this_val = old_this;
}

static void dukobj_finalizer(JSRuntime *rt, JSValueConst val)
{
	struct dukobj *o = JS_GetOpaque(val, dukobj_class_id);
	(void)rt;
	if (o == NULL) return;
	if (o->fin != NULL && !o->disarmed) call_finalizer(o->heap->fin, o->fin, JS_UNDEFINED, o);
	free(o);
}

static void dukfunc_finalizer(JSRuntime *rt, JSValueConst val)
{
	(void)rt;
	free(JS_GetOpaque(val, dukfunc_class_id));
}

static void dukthread_finalizer(JSRuntime *rt, JSValueConst val)
{
	duk_context *t = JS_GetOpaque(val, dukthread_class_id);
	(void)rt;
	if (t != NULL) {
		t->dead = true;   /* freed by reap_threads(), outside the GC */
		t->thread_obj = JS_UNDEFINED;
	}
}

static JSValue invoke_c(duk_context *c, duk_c_function fn, int nargs, JSValueConst this_val,
			int argc, JSValueConst *argv, bool ctor)
{
	JSContext *jc = c->jc;
	int old_base = c->base, old_top = c->top;
	bool old_ctor = c->ctor_call;
	JSValue old_this = c->this_val;
	JSValue result;
	catchpoint cp;
	int n = nargs < 0 ? argc : nargs;

	ensure(c, n);
	c->base = c->top;
	for (int i = 0; i < n; i++) push_val(c, i < argc ? JS_DupValue(jc, argv[i]) : JS_UNDEFINED);
	c->this_val = this_val;
	c->ctor_call = ctor;

	cp.prev = g_catch;
	g_catch = &cp;
	if (setjmp(cp.jb) == 0) {
		duk_ret_t r = fn(c);
		g_catch = cp.prev;
		if (r > 0) {
			result = c->top > c->base ? JS_DupValue(jc, c->stack[c->top - 1].v) : JS_UNDEFINED;
		} else if (r == 0) {
			result = JS_UNDEFINED;
		} else {
			result = JS_Throw(jc, new_error(c, -r, code_message(-r)));
		}
	} else {
		g_catch = cp.prev;
		result = JS_Throw(jc, cp.value);
	}
	set_top_abs(c, old_top);
	c->base = old_base;
	c->this_val = old_this;
	c->ctor_call = old_ctor;
	return result;
}

static JSValue dukfunc_call(JSContext *jc, JSValueConst func_obj, JSValueConst this_val,
			    int argc, JSValueConst *argv, int flags)
{
	struct dukfunc *f = JS_GetOpaque(func_obj, dukfunc_class_id);
	duk_context *c = JS_GetContextOpaque(jc);
	if (f == NULL || c == NULL) return JS_ThrowTypeError(jc, "not a function");
	if (!(flags & JS_CALL_FLAG_CONSTRUCTOR))
		return invoke_c(c, f->fn, f->nargs, this_val, argc, argv, false);

	/* new F(...): as in Duktape, `this` is a new object inheriting from
	 * new.target.prototype (this_val is new.target here), and the result
	 * is that object unless F returns another one. */
	JSValue proto = JS_GetPropertyStr(jc, this_val, "prototype");
	if (JS_IsException(proto)) return proto;
	JSValue obj = JS_NewObjectClass(jc, dukobj_class_id);
	if (JS_IsException(obj)) {
		JS_FreeValue(jc, proto);
		return obj;
	}
	struct dukobj *d = calloc(1, sizeof(*d));
	if (d == NULL) {
		JS_FreeValue(jc, proto);
		JS_FreeValue(jc, obj);
		return JS_ThrowOutOfMemory(jc);
	}
	d->heap = c->heap;
	JS_SetOpaque(obj, d);
	if (JS_IsObject(proto)) JS_SetPrototype(jc, obj, proto);
	JS_FreeValue(jc, proto);
	JSValue r = invoke_c(c, f->fn, f->nargs, obj, argc, argv, true);
	if (JS_IsException(r) || JS_IsObject(r)) {
		JS_FreeValue(jc, obj);
		return r;
	}
	JS_FreeValue(jc, r);
	return obj;
}

/* ---- contexts --------------------------------------------------------------- */

static int interrupt_handler(JSContext *jc, void *opaque)
{
	duk_heap *h = opaque;
	(void)jc;
	/* Duktape checks the time limit only while running script code, and
	 * NetSurf starts the clock in dukky_pcall(): outside a call into
	 * JavaScript (building prototypes, a new thread) there is no limit. */
	if (h->depth == 0) return 0;
	return dukky_check_timeout(h->mem.udata) ? 1 : 0;
}

static duk_context *new_thread_ctx(duk_heap *h, bool realm)
{
	duk_context *c = calloc(1, sizeof(*c));
	if (c == NULL) return NULL;
	c->heap = h;
	c->this_val = JS_UNDEFINED;
	c->thread_obj = JS_UNDEFINED;
	c->zombie_slot = -1;
	if (realm) {
		c->jc = JS_NewContext(h->rt);
		if (c->jc == NULL) {
			free(c);
			return NULL;
		}
		JS_SetContextOpaque(c->jc, c);
		JSValue tmp = JS_NewObject(c->jc);
		JS_SetClassProto(c->jc, dukobj_class_id, JS_GetPrototype(c->jc, tmp));
		JS_SetClassProto(c->jc, dukthread_class_id, JS_GetPrototype(c->jc, tmp));
		JS_FreeValue(c->jc, tmp);
		JS_SetClassProto(c->jc, dukfunc_class_id, JS_GetFunctionProto(c->jc));
	}
	return c;
}

static void free_thread_ctx(duk_context *c)
{
	if (c->global_fin != NULL && c->jc != NULL) {
		JSValue g = JS_GetGlobalObject(c->jc);
		call_finalizer(c, c->global_fin, g, NULL);
		JS_FreeValue(c->jc, g);
		c->global_fin = NULL;
	}
	if (!JS_IsUndefined(c->thread_obj)) JS_SetOpaque(c->thread_obj, NULL);
	set_top_abs(c, 0);
	free(c->stack);
	if (c->jc) JS_FreeContext(c->jc);
	free(c);
}

static void reap_threads(duk_heap *h)
{
	bool freed = false;
	if (h->reaping) return;
	h->reaping = true;
	for (duk_context **pp = &h->threads; *pp != NULL;) {
		duk_context *t = *pp;
		if (t->dead) {
			*pp = t->next;
			free_thread_ctx(t);
			freed = true;
		} else {
			pp = &t->next;
		}
	}
	h->reaping = false;
	if (freed) JS_RunGC(h->rt);
}

static void rejection_tracker(JSContext *jc, JSValueConst promise, JSValueConst reason,
			      bool is_handled, void *opaque)
{
	duk_heap *h = opaque;
	if (is_handled) {
		for (int i = 0; i < h->nrejected; i++) {
			if (JS_VALUE_GET_PTR(h->rejected[i].promise) != JS_VALUE_GET_PTR(promise)) continue;
			JS_FreeValueRT(h->rt, h->rejected[i].promise);
			JS_FreeValueRT(h->rt, h->rejected[i].reason);
			h->rejected[i] = h->rejected[--h->nrejected];
			return;
		}
		return;
	}
	if (h->nrejected == (int)(sizeof(h->rejected) / sizeof(h->rejected[0]))) return;
	h->rejected[h->nrejected].promise = JS_DupValue(jc, promise);
	h->rejected[h->nrejected].reason = JS_DupValue(jc, reason);
	h->nrejected++;
}

/* Prints a value with its stack, if it has one, after PREFIX. */
static void report_error(JSContext *jc, const char *prefix, JSValueConst e)
{
	const char *s = JS_ToCString(jc, e);
	JSValue st = JS_IsObject(e) ? JS_GetPropertyStr(jc, e, "stack") : JS_UNDEFINED;
	const char *ss = JS_IsString(st) ? JS_ToCString(jc, st) : NULL;
	fprintf(stderr, "netsurf: %s: %s\n%s", prefix, s ? s : "?", ss ? ss : "");
	if (ss) JS_FreeCString(jc, ss);
	if (s) JS_FreeCString(jc, s);
	JS_FreeValue(jc, st);
	if (JS_HasException(jc)) JS_FreeValue(jc, JS_GetException(jc));
}

static void report_rejections(duk_heap *h)
{
	while (h->nrejected > 0) {
		int i = --h->nrejected;
		report_error(h->main->jc, "uncaught (in promise)", h->rejected[i].reason);
		JS_FreeValueRT(h->rt, h->rejected[i].promise);
		JS_FreeValueRT(h->rt, h->rejected[i].reason);
	}
}

static void run_jobs(duk_heap *h)
{
	JSContext *jc;
	if (h->in_jobs) return;
	h->in_jobs = true;
	/* Jobs run script code: count them as a call into JavaScript so the
	 * time limit of the call that queued them applies (a promise chain
	 * that keeps queueing itself would otherwise never stop). */
	h->depth++;
	for (;;) {
		int r = JS_ExecutePendingJob(h->rt, &jc);
		if (r == 0) break;
		if (r < 0) {
			JSValue e = JS_GetException(jc);
			report_error(jc, "uncaught error in a JavaScript job", e);
			JS_FreeValue(jc, e);
		}
	}
	h->depth--;
	h->in_jobs = false;
	report_rejections(h);
}

duk_context *duk_create_heap(duk_alloc_function alloc_func, duk_realloc_function realloc_func,
			     duk_free_function free_func, void *heap_udata, duk_fatal_function fatal_handler)
{
	duk_heap *h = calloc(1, sizeof(*h));
	if (h == NULL) return NULL;
	h->mem.alloc_func = alloc_func;
	h->mem.realloc_func = realloc_func;
	h->mem.free_func = free_func;
	h->mem.udata = heap_udata;
	h->fatal = fatal_handler;
	h->rt = JS_NewRuntime();
	if (h->rt == NULL) {
		free(h);
		return NULL;
	}
	/* Programs get a 1 MiB stack; leave half of it to NetSurf. */
	JS_SetMaxStackSize(h->rt, 512 * 1024);
	JS_SetInterruptHandler(h->rt, interrupt_handler, h);
	JS_SetHostPromiseRejectionTracker(h->rt, rejection_tracker, h);

	JSClassDef objdef = { .class_name = "Object", .finalizer = dukobj_finalizer };
	JSClassDef fundef = { .class_name = "Function", .finalizer = dukfunc_finalizer, .call = dukfunc_call };
	JSClassDef thrdef = { .class_name = "Thread", .finalizer = dukthread_finalizer };
	JS_NewClassID(h->rt, &dukobj_class_id);
	JS_NewClassID(h->rt, &dukfunc_class_id);
	JS_NewClassID(h->rt, &dukthread_class_id);
	JS_NewClass(h->rt, dukobj_class_id, &objdef);
	JS_NewClass(h->rt, dukfunc_class_id, &fundef);
	JS_NewClass(h->rt, dukthread_class_id, &thrdef);

	h->main = new_thread_ctx(h, true);
	h->fin = new_thread_ctx(h, false);
	if (h->main == NULL || h->fin == NULL) {
		free(h->fin);
		if (h->main) free_thread_ctx(h->main);
		JS_FreeRuntime(h->rt);
		free(h);
		return NULL;
	}
	h->fin_atom = JS_DupAtom(h->main->jc, hidden_atom(h, h->main->jc, "\xFF\xFF" "duk_finalizer", 15));
	return h->main;
}

void duk_destroy_heap(duk_context *ctx)
{
	duk_heap *h = ctx->heap;
	for (duk_context *t = h->threads; t != NULL; t = t->next) t->dead = true;
	reap_threads(h);
	for (int i = 0; i < h->nrejected; i++) {
		JS_FreeValueRT(h->rt, h->rejected[i].promise);
		JS_FreeValueRT(h->rt, h->rejected[i].reason);
	}
	h->nrejected = 0;
	free_thread_ctx(h->main);
	JS_RunGC(h->rt);
	JS_FreeAtomRT(h->rt, h->fin_atom);
	for (int i = 0; i < h->nkeys; i++) JS_FreeAtomRT(h->rt, h->keys[i].atom);
	/* The remaining objects are freed (and finalized) here; finalizers
	 * compare atoms only, so the table stays until afterwards. */
	JS_FreeRuntime(h->rt);
	for (int i = 0; i < h->nkeys; i++) free(h->keys[i].name);
	free(h->keys);
	free(h->fin->stack);
	free(h->fin);
	free(h);
}

void duk_get_memory_functions(duk_context *ctx, duk_memory_functions *out_funcs)
{
	*out_funcs = ctx->heap->mem;
}

void duk_gc(duk_context *ctx, duk_uint_t flags)
{
	(void)flags;
	JS_RunGC(ctx->heap->rt);
	reap_threads(ctx->heap);
}

duk_idx_t duk_push_thread(duk_context *ctx)
{
	duk_heap *h = ctx->heap;
	duk_context *t = new_thread_ctx(h, true);
	if (t == NULL) throw_error(ctx, DUK_ERR_ERROR, "cannot create a thread");
	JSValue o = JS_NewObjectClass(ctx->jc, dukthread_class_id);
	JS_SetOpaque(o, t);
	t->thread_obj = o;
	t->next = h->threads;
	h->threads = t;
	push_val(ctx, o);
	return ctx->top - 1 - ctx->base;
}

duk_context *duk_require_context(duk_context *ctx, duk_idx_t idx)
{
	duk_context *t = JS_GetOpaque(req_slot(ctx, idx)->v, dukthread_class_id);
	if (t == NULL) throw_error(ctx, DUK_ERR_TYPE_ERROR, "thread required");
	return t;
}

/* ---- the global object --------------------------------------------------- */

void duk_push_global_object(duk_context *ctx)
{
	push_val(ctx, JS_GetGlobalObject(ctx->jc));
}

/* Makes the object on the top the global object: its own properties and its
 * prototype move to the realm's global object, and its finalizer runs when
 * the thread is freed. */
void duk_set_global_object(duk_context *ctx)
{
	JSContext *jc = ctx->jc;
	JSValue w = dup(ctx, req_slot(ctx, -1)->v);
	JSValue g = JS_GetGlobalObject(jc);
	JSPropertyEnum *tab = NULL;
	uint32_t len = 0;

	duk_pop(ctx);
	if (JS_GetOwnPropertyNames(jc, &tab, &len, w,
				   JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_PRIVATE_MASK) == 0) {
		for (uint32_t i = 0; i < len; i++) {
			JSPropertyDescriptor d;
			if (JS_GetOwnProperty(jc, &d, w, tab[i].atom) <= 0) continue;
			int fl = JS_PROP_HAS_CONFIGURABLE | JS_PROP_HAS_ENUMERABLE |
				 (d.flags & (JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE));
			if (d.flags & JS_PROP_GETSET)
				fl |= JS_PROP_HAS_GET | JS_PROP_HAS_SET;
			else
				fl |= JS_PROP_HAS_VALUE | JS_PROP_HAS_WRITABLE | (d.flags & JS_PROP_WRITABLE);
			JS_DefineProperty(jc, g, tab[i].atom, d.value, d.getter, d.setter, fl);
			JS_FreeValue(jc, d.value);
			JS_FreeValue(jc, d.getter);
			JS_FreeValue(jc, d.setter);
		}
		JS_FreePropertyEnum(jc, tab, len);
	}
	JSValue proto = JS_GetPrototype(jc, w);
	if (JS_IsObject(proto)) JS_SetPrototype(jc, g, proto);
	JS_FreeValue(jc, proto);

	struct dukobj *o = JS_GetOpaque(w, dukobj_class_id);
	if (o != NULL) {
		ctx->global_fin = o->fin;
		o->disarmed = true;
	}
	JS_FreeValue(jc, g);
	JS_FreeValue(jc, w);
}

/* ---- properties ------------------------------------------------------------ */

static JSValue get_hidden(duk_context *c, JSValueConst obj, JSAtom a)
{
	JSContext *jc = c->jc;
	JSValue o = JS_DupValue(jc, obj);
	while (JS_IsObject(o)) {
		JSPropertyDescriptor d;
		int r = JS_GetOwnProperty(jc, &d, o, a);
		if (r < 0) {
			JS_FreeValue(jc, o);
			return JS_EXCEPTION;
		}
		if (r > 0) {
			JS_FreeValue(jc, o);
			JS_FreeValue(jc, d.getter);
			JS_FreeValue(jc, d.setter);
			return d.value;
		}
		JSValue p = JS_GetPrototype(jc, o);
		JS_FreeValue(jc, o);
		o = p;
	}
	JS_FreeValue(jc, o);
	return JS_UNDEFINED;
}

static JSValue get_prop_atom(duk_context *c, JSValueConst obj, JSAtom a, bool hidden)
{
	if (hidden) return get_hidden(c, obj, a);
	return JS_GetProperty(c->jc, obj, a);
}

/* Stores V (owned) as property A of OBJ. Returns 0, or -1 with an exception. */
static int put_prop_atom(duk_context *c, JSValueConst obj, JSAtom a, bool hidden, JSValue v)
{
	if (hidden) {
		if (!JS_IsObject(obj)) {
			freev(c, v);
			return 0;
		}
		struct dukobj *o = JS_GetOpaque(obj, dukobj_class_id);
		if (o != NULL) mirror_set(o, a, v);
		return JS_DefinePropertyValue(c->jc, obj, a, v, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0 ? -1 : 0;
	}
	return JS_SetProperty(c->jc, obj, a, v) < 0 ? -1 : 0;
}

/* While a finalizer runs, index 0 is the object being freed: only its
 * mirrored hidden properties can be read. */
static bool zombie_get(duk_context *c, duk_idx_t obj_idx, const char *key, size_t len)
{
	if (c->zombie == NULL || abs_idx(c, obj_idx) != c->zombie_slot) return false;
	JSValue v = JS_UNDEFINED;
	if (is_hidden(key, len)) {
		JSAtom a = hidden_atom(c->heap, NULL, key, len);
		for (int i = 0; a != JS_ATOM_NULL && i < c->zombie->nmirror; i++)
			if (c->zombie->mirror[i].atom == a) v = JS_NewFloat64(NULL, c->zombie->mirror[i].value);
	}
	push_val(c, v);
	return true;
}

duk_bool_t duk_get_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	slot_t *ks = req_slot(ctx, -1);
	if (ctx->zombie != NULL && abs_idx(ctx, obj_idx) == ctx->zombie_slot) {
		slot_set(ctx, ks, JS_UNDEFINED);
		return 0;
	}
	JSValue obj = dup(ctx, req_slot(ctx, obj_idx)->v);
	bool hidden;
	JSAtom a = value_atom(ctx, ks->v, &hidden);
	JSValue v = get_prop_atom(ctx, obj, a, hidden);
	JS_FreeAtom(ctx->jc, a);
	freev(ctx, obj);
	if (JS_IsException(v)) {
		duk_pop(ctx);
		throw_pending(ctx);
	}
	slot_set(ctx, &ctx->stack[ctx->top - 1], v);
	return !JS_IsUndefined(v);
}

duk_bool_t duk_get_prop_string(duk_context *ctx, duk_idx_t obj_idx, const char *key)
{
	size_t len = strlen(key);
	if (zombie_get(ctx, obj_idx, key, len)) return !JS_IsUndefined(ctx->stack[ctx->top - 1].v);
	JSValue obj = dup(ctx, req_slot(ctx, obj_idx)->v);
	bool hidden;
	JSAtom a = cstr_atom(ctx, key, len, &hidden);
	JSValue v = get_prop_atom(ctx, obj, a, hidden);
	JS_FreeAtom(ctx->jc, a);
	freev(ctx, obj);
	if (JS_IsException(v)) throw_pending(ctx);
	push_val(ctx, v);
	return !JS_IsUndefined(v);
}

duk_bool_t duk_get_prop_index(duk_context *ctx, duk_idx_t obj_idx, duk_uarridx_t arr_idx)
{
	JSValue obj = dup(ctx, req_slot(ctx, obj_idx)->v);
	JSValue v = JS_GetPropertyUint32(ctx->jc, obj, arr_idx);
	freev(ctx, obj);
	if (JS_IsException(v)) throw_pending(ctx);
	push_val(ctx, v);
	return !JS_IsUndefined(v);
}

duk_bool_t duk_put_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	JSValue obj = dup(ctx, req_slot(ctx, obj_idx)->v);
	slot_t *ks = req_slot(ctx, -2);
	JSValue v = dup(ctx, req_slot(ctx, -1)->v);
	bool hidden;
	JSAtom a = value_atom(ctx, ks->v, &hidden);
	int r = put_prop_atom(ctx, obj, a, hidden, v);
	JS_FreeAtom(ctx->jc, a);
	freev(ctx, obj);
	duk_pop_2(ctx);
	if (r < 0) throw_pending(ctx);
	return 1;
}

duk_bool_t duk_put_prop_string(duk_context *ctx, duk_idx_t obj_idx, const char *key)
{
	JSValue obj = dup(ctx, req_slot(ctx, obj_idx)->v);
	JSValue v = dup(ctx, req_slot(ctx, -1)->v);
	bool hidden;
	JSAtom a = cstr_atom(ctx, key, strlen(key), &hidden);
	int r = put_prop_atom(ctx, obj, a, hidden, v);
	JS_FreeAtom(ctx->jc, a);
	freev(ctx, obj);
	duk_pop(ctx);
	if (r < 0) throw_pending(ctx);
	return 1;
}

duk_bool_t duk_put_prop_index(duk_context *ctx, duk_idx_t obj_idx, duk_uarridx_t arr_idx)
{
	JSValue obj = dup(ctx, req_slot(ctx, obj_idx)->v);
	JSValue v = dup(ctx, req_slot(ctx, -1)->v);
	int r = JS_SetPropertyUint32(ctx->jc, obj, arr_idx, v);
	freev(ctx, obj);
	duk_pop(ctx);
	if (r < 0) throw_pending(ctx);
	return 1;
}

duk_bool_t duk_del_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	JSValue obj = dup(ctx, req_slot(ctx, obj_idx)->v);
	bool hidden;
	JSAtom a = value_atom(ctx, req_slot(ctx, -1)->v, &hidden);
	duk_pop(ctx);
	int r = JS_DeleteProperty(ctx->jc, obj, a, 0);
	JS_FreeAtom(ctx->jc, a);
	freev(ctx, obj);
	if (r < 0) throw_pending(ctx);
	return r > 0;
}

duk_bool_t duk_del_prop_string(duk_context *ctx, duk_idx_t obj_idx, const char *key)
{
	JSValue obj = dup(ctx, req_slot(ctx, obj_idx)->v);
	bool hidden;
	JSAtom a = cstr_atom(ctx, key, strlen(key), &hidden);
	(void)hidden;
	int r = JS_DeleteProperty(ctx->jc, obj, a, 0);
	JS_FreeAtom(ctx->jc, a);
	freev(ctx, obj);
	if (r < 0) throw_pending(ctx);
	return r > 0;
}

duk_bool_t duk_del_prop_index(duk_context *ctx, duk_idx_t obj_idx, duk_uarridx_t arr_idx)
{
	JSValue obj = dup(ctx, req_slot(ctx, obj_idx)->v);
	JSAtom a = JS_NewAtomUInt32(ctx->jc, arr_idx);
	int r = JS_DeleteProperty(ctx->jc, obj, a, 0);
	JS_FreeAtom(ctx->jc, a);
	freev(ctx, obj);
	if (r < 0) throw_pending(ctx);
	return r > 0;
}

duk_bool_t duk_has_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	JSValue obj = dup(ctx, req_slot(ctx, obj_idx)->v);
	bool hidden;
	JSAtom a = value_atom(ctx, req_slot(ctx, -1)->v, &hidden);
	int r;
	if (hidden) {
		JSValue v = get_hidden(ctx, obj, a);
		r = JS_IsException(v) ? -1 : !JS_IsUndefined(v);
		freev(ctx, v);
	} else {
		r = JS_IsObject(obj) ? JS_HasProperty(ctx->jc, obj, a) : 0;
	}
	JS_FreeAtom(ctx->jc, a);
	freev(ctx, obj);
	duk_pop(ctx);
	if (r < 0) throw_pending(ctx);
	return r > 0;
}

void duk_def_prop(duk_context *ctx, duk_idx_t obj_idx, duk_uint_t flags)
{
	JSContext *jc = ctx->jc;
	JSValue obj = dup(ctx, req_slot(ctx, obj_idx)->v);
	int n = 1 + !!(flags & DUK_DEFPROP_HAVE_VALUE) + !!(flags & DUK_DEFPROP_HAVE_GETTER) +
		!!(flags & DUK_DEFPROP_HAVE_SETTER);
	int k = ctx->top - n;
	if (k < ctx->base) throw_error(ctx, DUK_ERR_RANGE_ERROR, "duk_def_prop: stack underflow");
	int i = k + 1;
	JSValue val = JS_UNDEFINED, get = JS_UNDEFINED, set = JS_UNDEFINED;
	int qf = 0;
	if (flags & DUK_DEFPROP_HAVE_VALUE) { val = ctx->stack[i++].v; qf |= JS_PROP_HAS_VALUE; }
	if (flags & DUK_DEFPROP_HAVE_GETTER) { get = ctx->stack[i++].v; qf |= JS_PROP_HAS_GET; }
	if (flags & DUK_DEFPROP_HAVE_SETTER) { set = ctx->stack[i++].v; qf |= JS_PROP_HAS_SET; }
	if (flags & DUK_DEFPROP_HAVE_WRITABLE)
		qf |= JS_PROP_HAS_WRITABLE | ((flags & DUK_DEFPROP_WRITABLE) ? JS_PROP_WRITABLE : 0);
	if (flags & DUK_DEFPROP_HAVE_ENUMERABLE)
		qf |= JS_PROP_HAS_ENUMERABLE | ((flags & DUK_DEFPROP_ENUMERABLE) ? JS_PROP_ENUMERABLE : 0);
	if (flags & DUK_DEFPROP_HAVE_CONFIGURABLE)
		qf |= JS_PROP_HAS_CONFIGURABLE | ((flags & DUK_DEFPROP_CONFIGURABLE) ? JS_PROP_CONFIGURABLE : 0);
	bool hidden;
	JSAtom a = value_atom(ctx, ctx->stack[k].v, &hidden);
	/* The bindings define the members of NetSurf's DOM classes not
	 * configurable; CykOS's DOM polyfill replaces the stubs among them. */
	if (!hidden)
		qf |= JS_PROP_HAS_CONFIGURABLE | JS_PROP_CONFIGURABLE;
	if (hidden && (qf & JS_PROP_HAS_VALUE)) {
		struct dukobj *o = JS_GetOpaque(obj, dukobj_class_id);
		if (o != NULL) mirror_set(o, a, val);
	}
	int r = JS_DefineProperty(jc, obj, a, val, get, set, qf | JS_PROP_THROW);
	JS_FreeAtom(jc, a);
	freev(ctx, obj);
	set_top_abs(ctx, k);
	if (r < 0) throw_pending(ctx);
}

/* The C function of a finalizer value: dukfunc objects only. */
static duk_c_function c_function_of(JSValueConst f)
{
	struct dukfunc *d = JS_GetOpaque(f, dukfunc_class_id);
	return d ? d->fn : NULL;
}

/* The finalizer on OBJ or its prototypes. */
static duk_c_function find_finalizer(duk_context *c, JSValueConst obj)
{
	JSValue f = get_hidden(c, obj, c->heap->fin_atom);
	duk_c_function fn = JS_IsException(f) ? NULL : c_function_of(f);
	if (JS_IsException(f)) JS_FreeValue(c->jc, JS_GetException(c->jc));
	freev(c, f);
	return fn;
}

void duk_get_prototype(duk_context *ctx, duk_idx_t idx)
{
	JSValue v = JS_GetPrototype(ctx->jc, req_slot(ctx, idx)->v);
	if (JS_IsException(v)) throw_pending(ctx);
	push_val(ctx, v);
}

void duk_set_prototype(duk_context *ctx, duk_idx_t idx)
{
	JSValue obj = dup(ctx, req_slot(ctx, idx)->v);
	JSValue proto = dup(ctx, req_slot(ctx, -1)->v);
	duk_pop(ctx);
	int r = JS_SetPrototype(ctx->jc, obj, proto);
	struct dukobj *o = JS_GetOpaque(obj, dukobj_class_id);
	if (r >= 0 && o != NULL) o->fin = find_finalizer(ctx, obj);
	freev(ctx, proto);
	freev(ctx, obj);
	if (r < 0) throw_pending(ctx);
}

void duk_set_finalizer(duk_context *ctx, duk_idx_t idx)
{
	JSValue obj = dup(ctx, req_slot(ctx, idx)->v);
	JSValue f = dup(ctx, req_slot(ctx, -1)->v);
	duk_pop(ctx);
	if (JS_IsObject(obj)) {
		struct dukobj *o = JS_GetOpaque(obj, dukobj_class_id);
		if (o != NULL) o->fin = c_function_of(f);
		JS_DefinePropertyValue(ctx->jc, obj, ctx->heap->fin_atom, f, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
	} else {
		freev(ctx, f);
	}
	freev(ctx, obj);
}

duk_bool_t duk_get_global_string(duk_context *ctx, const char *key)
{
	JSValue g = JS_GetGlobalObject(ctx->jc);
	bool hidden;
	JSAtom a = cstr_atom(ctx, key, strlen(key), &hidden);
	JSValue v = get_prop_atom(ctx, g, a, hidden);
	JS_FreeAtom(ctx->jc, a);
	JS_FreeValue(ctx->jc, g);
	if (JS_IsException(v)) throw_pending(ctx);
	push_val(ctx, v);
	return !JS_IsUndefined(v);
}

duk_bool_t duk_put_global_string(duk_context *ctx, const char *key)
{
	JSValue g = JS_GetGlobalObject(ctx->jc);
	JSValue v = dup(ctx, req_slot(ctx, -1)->v);
	bool hidden;
	JSAtom a = cstr_atom(ctx, key, strlen(key), &hidden);
	int r = put_prop_atom(ctx, g, a, hidden, v);
	JS_FreeAtom(ctx->jc, a);
	JS_FreeValue(ctx->jc, g);
	duk_pop(ctx);
	if (r < 0) throw_pending(ctx);
	return 1;
}

/* ---- stack manipulation --------------------------------------------------- */

duk_idx_t duk_get_top(duk_context *ctx)
{
	return ctx->top - ctx->base;
}

void duk_set_top(duk_context *ctx, duk_idx_t idx)
{
	int a = idx < 0 ? ctx->top + idx : ctx->base + idx;
	if (a < ctx->base) throw_error(ctx, DUK_ERR_RANGE_ERROR, "invalid stack top");
	set_top_abs(ctx, a);
}

duk_idx_t duk_normalize_index(duk_context *ctx, duk_idx_t idx)
{
	int a = abs_idx(ctx, idx);
	return a < 0 ? DUK_INVALID_INDEX : a - ctx->base;
}

void duk_dup(duk_context *ctx, duk_idx_t from_idx)
{
	push_val(ctx, dup(ctx, req_slot(ctx, from_idx)->v));
}

void duk_dup_top(duk_context *ctx)
{
	duk_dup(ctx, -1);
}

void duk_insert(duk_context *ctx, duk_idx_t to_idx)
{
	int a = abs_idx(ctx, to_idx);
	if (a < 0) throw_error(ctx, DUK_ERR_RANGE_ERROR, "invalid stack index");
	slot_t tmp = ctx->stack[ctx->top - 1];
	memmove(&ctx->stack[a + 1], &ctx->stack[a], (size_t)(ctx->top - 1 - a) * sizeof(slot_t));
	ctx->stack[a] = tmp;
}

void duk_replace(duk_context *ctx, duk_idx_t to_idx)
{
	int a = abs_idx(ctx, to_idx);
	if (a < 0) throw_error(ctx, DUK_ERR_RANGE_ERROR, "invalid stack index");
	if (a == ctx->top - 1) {
		duk_pop(ctx);
		return;
	}
	slot_free(ctx, &ctx->stack[a]);
	ctx->stack[a] = ctx->stack[--ctx->top];
}

void duk_remove(duk_context *ctx, duk_idx_t idx)
{
	int a = abs_idx(ctx, idx);
	if (a < 0) throw_error(ctx, DUK_ERR_RANGE_ERROR, "invalid stack index");
	slot_free(ctx, &ctx->stack[a]);
	memmove(&ctx->stack[a], &ctx->stack[a + 1], (size_t)(ctx->top - 1 - a) * sizeof(slot_t));
	ctx->top--;
}

void duk_pop_n(duk_context *ctx, duk_idx_t count)
{
	if (count < 0 || ctx->top - count < ctx->base)
		throw_error(ctx, DUK_ERR_RANGE_ERROR, "value stack underflow");
	set_top_abs(ctx, ctx->top - count);
}

void duk_pop(duk_context *ctx) { duk_pop_n(ctx, 1); }
void duk_pop_2(duk_context *ctx) { duk_pop_n(ctx, 2); }
void duk_pop_3(duk_context *ctx) { duk_pop_n(ctx, 3); }

/* ---- pushing ------------------------------------------------------------------ */

void duk_push_undefined(duk_context *ctx) { push_val(ctx, JS_UNDEFINED); }
void duk_push_null(duk_context *ctx) { push_val(ctx, JS_NULL); }
void duk_push_boolean(duk_context *ctx, duk_bool_t val) { push_val(ctx, JS_NewBool(ctx->jc, val != 0)); }
void duk_push_int(duk_context *ctx, duk_int_t val) { push_val(ctx, JS_NewInt32(ctx->jc, val)); }
void duk_push_uint(duk_context *ctx, duk_uint_t val) { push_val(ctx, JS_NewUint32(ctx->jc, val)); }
void duk_push_number(duk_context *ctx, duk_double_t val) { push_val(ctx, JS_NewNumber(ctx->jc, val)); }

void duk_push_pointer(duk_context *ctx, void *p)
{
	push_val(ctx, JS_NewFloat64(ctx->jc, (double)(uintptr_t)p));
}

const char *duk_push_lstring(duk_context *ctx, const char *str, duk_size_t len)
{
	if (str == NULL) len = 0;
	if (str != NULL && is_hidden(str, len)) {
		JSAtom a = hidden_atom(ctx->heap, ctx->jc, str, len);
		push_val(ctx, JS_AtomToValue(ctx->jc, a));
	} else {
		push_val(ctx, JS_NewStringLen(ctx->jc, str ? str : "", len));
	}
	/* NetSurf does not use the result: the C string is made on demand. */
	return str;
}

const char *duk_push_string(duk_context *ctx, const char *str)
{
	if (str == NULL) {
		duk_push_null(ctx);
		return NULL;
	}
	return duk_push_lstring(ctx, str, strlen(str));
}

const char *duk_push_sprintf(duk_context *ctx, const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n < 0) n = 0;
	if ((size_t)n < sizeof(buf)) return duk_push_lstring(ctx, buf, (size_t)n);
	char *big = malloc((size_t)n + 1);
	if (big == NULL) return duk_push_lstring(ctx, buf, sizeof(buf) - 1);
	va_start(ap, fmt);
	vsnprintf(big, (size_t)n + 1, fmt, ap);
	va_end(ap);
	const char *r = duk_push_lstring(ctx, big, (size_t)n);
	free(big);
	return r;
}

duk_idx_t duk_push_object(duk_context *ctx)
{
	JSValue o = JS_NewObjectClass(ctx->jc, dukobj_class_id);
	if (JS_IsException(o)) throw_pending(ctx);
	struct dukobj *d = calloc(1, sizeof(*d));
	if (d == NULL) {
		JS_FreeValue(ctx->jc, o);
		throw_error(ctx, DUK_ERR_ERROR, "out of memory");
	}
	d->heap = ctx->heap;
	JS_SetOpaque(o, d);
	push_val(ctx, o);
	return ctx->top - 1 - ctx->base;
}

duk_idx_t duk_push_array(duk_context *ctx)
{
	push_val(ctx, JS_NewArray(ctx->jc));
	return ctx->top - 1 - ctx->base;
}

void duk_push_this(duk_context *ctx)
{
	push_val(ctx, dup(ctx, ctx->this_val));
}

duk_idx_t duk_push_c_function(duk_context *ctx, duk_c_function func, duk_idx_t nargs)
{
	JSValue f = JS_NewObjectClass(ctx->jc, dukfunc_class_id);
	if (JS_IsException(f)) throw_pending(ctx);
	struct dukfunc *d = malloc(sizeof(*d));
	if (d == NULL) {
		JS_FreeValue(ctx->jc, f);
		throw_error(ctx, DUK_ERR_ERROR, "out of memory");
	}
	d->fn = func;
	d->nargs = nargs;
	JS_SetOpaque(f, d);
	/* Duktape's C functions can all be called with new (and extended:
	 * class X extends HTMLElement). */
	JS_SetConstructorBit(ctx->jc, f, true);
	JS_DefinePropertyValueStr(ctx->jc, f, "length", JS_NewInt32(ctx->jc, nargs < 0 ? 0 : nargs),
				  JS_PROP_CONFIGURABLE);
	push_val(ctx, f);
	return ctx->top - 1 - ctx->base;
}

duk_idx_t duk_push_error_object(duk_context *ctx, duk_errcode_t err_code, const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	push_val(ctx, new_error(ctx, err_code, buf));
	return ctx->top - 1 - ctx->base;
}

void *duk_push_buffer(duk_context *ctx, duk_size_t size, duk_bool_t dynamic)
{
	(void)dynamic;
	JSValue ab = JS_NewArrayBufferCopy(ctx->jc, NULL, size);
	if (JS_IsException(ab)) throw_pending(ctx);
	size_t got = 0;
	uint8_t *p = JS_GetArrayBuffer(ctx->jc, &got, ab);
	push_val(ctx, ab);
	return p;
}

/* The memory of an ArrayBuffer made from a malloc() block. */
static void *owned_buffer_realloc(JSRuntime *rt, void *opaque, void *ptr, size_t size)
{
	(void)rt;
	(void)opaque;
	if (size == 0) {
		free(ptr);
		return NULL;
	}
	return realloc(ptr, size);
}

void duk_cykos_push_owned_buffer(duk_context *ctx, void *buf, duk_size_t size)
{
	/* No throw: callers may run outside a protected call. */
	JSValue ab = JS_NewArrayBuffer(ctx->jc, buf, size, 0, owned_buffer_realloc, NULL, false);
	if (JS_IsException(ab)) {
		free(buf);
		JS_FreeValue(ctx->jc, JS_GetException(ctx->jc));
		ab = JS_UNDEFINED;
	}
	push_val(ctx, ab);
}

void duk_push_buffer_object(duk_context *ctx, duk_idx_t idx_buffer, duk_size_t byte_offset,
			    duk_size_t byte_length, duk_uint_t flags)
{
	JSValue args[3];
	args[0] = req_slot(ctx, idx_buffer)->v;
	args[1] = JS_NewFloat64(ctx->jc, (double)byte_offset);
	args[2] = JS_NewFloat64(ctx->jc, (double)byte_length);
	JSValue ta = JS_NewTypedArray(ctx->jc, 3, args,
				      flags == DUK_BUFOBJ_UINT8ARRAY ? JS_TYPED_ARRAY_UINT8 : JS_TYPED_ARRAY_UINT8C);
	if (JS_IsException(ta)) throw_pending(ctx);
	push_val(ctx, ta);
}

void duk_push_context_dump(duk_context *ctx)
{
	duk_push_sprintf(ctx, "ctx: top=%d", ctx->top - ctx->base);
}

/* ---- types ---------------------------------------------------------------------- */

static bool is_hidden_value(duk_context *c, JSValueConst v)
{
	if (!JS_IsSymbol(v) || c->jc == NULL) return false;
	JSAtom a = JS_ValueToAtom(c->jc, v);
	bool r = hidden_by_atom(c->heap, a) != NULL;
	JS_FreeAtom(c->jc, a);
	return r;
}

duk_int_t duk_get_type(duk_context *ctx, duk_idx_t idx)
{
	slot_t *s = get_slot(ctx, idx);
	if (s == NULL) return DUK_TYPE_NONE;
	JSValue v = s->v;
	if (JS_IsUndefined(v)) return DUK_TYPE_UNDEFINED;
	if (JS_IsNull(v)) return DUK_TYPE_NULL;
	if (JS_IsBool(v)) return DUK_TYPE_BOOLEAN;
	if (JS_IsNumber(v) || JS_IsBigInt(v)) return DUK_TYPE_NUMBER;
	if (JS_IsString(v) || JS_IsSymbol(v)) return DUK_TYPE_STRING;
	return DUK_TYPE_OBJECT;
}

duk_bool_t duk_check_type(duk_context *ctx, duk_idx_t idx, duk_int_t type)
{
	return duk_get_type(ctx, idx) == type;
}

duk_bool_t duk_is_undefined(duk_context *ctx, duk_idx_t idx) { return duk_get_type(ctx, idx) == DUK_TYPE_UNDEFINED; }
duk_bool_t duk_is_null(duk_context *ctx, duk_idx_t idx) { return duk_get_type(ctx, idx) == DUK_TYPE_NULL; }
duk_bool_t duk_is_boolean(duk_context *ctx, duk_idx_t idx) { return duk_get_type(ctx, idx) == DUK_TYPE_BOOLEAN; }
duk_bool_t duk_is_number(duk_context *ctx, duk_idx_t idx) { return duk_get_type(ctx, idx) == DUK_TYPE_NUMBER; }
duk_bool_t duk_is_object(duk_context *ctx, duk_idx_t idx) { return duk_get_type(ctx, idx) == DUK_TYPE_OBJECT; }

duk_bool_t duk_is_string(duk_context *ctx, duk_idx_t idx)
{
	slot_t *s = get_slot(ctx, idx);
	return s != NULL && (JS_IsString(s->v) || is_hidden_value(ctx, s->v));
}

duk_bool_t duk_is_function(duk_context *ctx, duk_idx_t idx)
{
	slot_t *s = get_slot(ctx, idx);
	return s != NULL && ctx->jc != NULL && JS_IsFunction(ctx->jc, s->v);
}

/* ---- reading ---------------------------------------------------------------------- */

static const char *slot_cstr(duk_context *c, slot_t *s, size_t *out_len)
{
	if (s->str == NULL) {
		if (c->jc == NULL) return NULL;
		if (JS_IsSymbol(s->v)) {
			JSAtom a = JS_ValueToAtom(c->jc, s->v);
			const hidden_key *k = hidden_by_atom(c->heap, a);
			JS_FreeAtom(c->jc, a);
			if (k == NULL) return NULL;
			s->str = k->name;
			s->len = k->len;
			s->owned = false;
		} else if (JS_IsString(s->v)) {
			size_t l = 0;
			const char *p = JS_ToCStringLen(c->jc, &l, s->v);
			if (p == NULL) {
				JS_FreeValue(c->jc, JS_GetException(c->jc));
				return NULL;
			}
			s->str = p;
			s->len = l;
			s->owned = true;
		} else {
			return NULL;
		}
	}
	if (out_len) *out_len = s->len;
	return s->str;
}

static int clamp_int(double d, double lo, double hi)
{
	if (isnan(d)) return 0;
	if (d < lo) d = lo;
	if (d > hi) d = hi;
	return (int)d;
}

duk_bool_t duk_get_boolean(duk_context *ctx, duk_idx_t idx)
{
	JSValue v = val_at(ctx, idx);
	return JS_IsBool(v) ? JS_VALUE_GET_BOOL(v) != 0 : 0;
}

duk_int_t duk_get_int(duk_context *ctx, duk_idx_t idx)
{
	JSValue v = val_at(ctx, idx);
	return JS_IsNumber(v) ? clamp_int(trunc(num_of(v)), INT_MIN, INT_MAX) : 0;
}

duk_uint_t duk_get_uint(duk_context *ctx, duk_idx_t idx)
{
	JSValue v = val_at(ctx, idx);
	if (!JS_IsNumber(v)) return 0;
	double d = trunc(num_of(v));
	if (isnan(d) || d < 0) return 0;
	if (d > (double)UINT_MAX) return UINT_MAX;
	return (duk_uint_t)d;
}

duk_double_t duk_get_number(duk_context *ctx, duk_idx_t idx)
{
	return num_of(val_at(ctx, idx));
}

const char *duk_get_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *out_len)
{
	slot_t *s = get_slot(ctx, idx);
	if (out_len) *out_len = 0;
	return s ? slot_cstr(ctx, s, out_len) : NULL;
}

const char *duk_get_string(duk_context *ctx, duk_idx_t idx)
{
	return duk_get_lstring(ctx, idx, NULL);
}

void *duk_get_pointer(duk_context *ctx, duk_idx_t idx)
{
	JSValue v = val_at(ctx, idx);
	if (!JS_IsNumber(v)) return NULL;
	return (void *)(uintptr_t)(uint32_t)num_of(v);
}

duk_size_t duk_get_length(duk_context *ctx, duk_idx_t idx)
{
	slot_t *s = get_slot(ctx, idx);
	if (s == NULL || !(JS_IsString(s->v) || JS_IsObject(s->v))) return 0;
	int64_t len = 0;
	if (JS_GetLength(ctx->jc, s->v, &len) < 0) {
		JS_FreeValue(ctx->jc, JS_GetException(ctx->jc));
		return 0;
	}
	return len < 0 ? 0 : (duk_size_t)len;
}

/* ---- coercion ------------------------------------------------------------------ */

duk_bool_t duk_to_boolean(duk_context *ctx, duk_idx_t idx)
{
	slot_t *s = req_slot(ctx, idx);
	int b = JS_ToBool(ctx->jc, s->v);
	if (b < 0) throw_pending(ctx);
	slot_set(ctx, s, JS_NewBool(ctx->jc, b != 0));
	return b != 0;
}

duk_double_t duk_to_number(duk_context *ctx, duk_idx_t idx)
{
	slot_t *s = req_slot(ctx, idx);
	double d;
	if (JS_ToFloat64(ctx->jc, &d, s->v) < 0) throw_pending(ctx);
	slot_set(ctx, &ctx->stack[abs_idx(ctx, idx)], JS_NewFloat64(ctx->jc, d));
	return d;
}

duk_int_t duk_to_int(duk_context *ctx, duk_idx_t idx)
{
	double d = trunc(duk_to_number(ctx, idx));
	if (isnan(d)) d = 0;
	slot_set(ctx, req_slot(ctx, idx), JS_NewFloat64(ctx->jc, d));
	return clamp_int(d, INT_MIN, INT_MAX);
}

duk_uint_t duk_to_uint(duk_context *ctx, duk_idx_t idx)
{
	double d = trunc(duk_to_number(ctx, idx));
	if (isnan(d) || d < 0) d = 0;
	if (d > (double)UINT_MAX) d = (double)UINT_MAX;
	slot_set(ctx, req_slot(ctx, idx), JS_NewFloat64(ctx->jc, d));
	return (duk_uint_t)d;
}

duk_uint32_t duk_to_uint32(duk_context *ctx, duk_idx_t idx)
{
	slot_t *s = req_slot(ctx, idx);
	int32_t i;
	if (JS_ToInt32(ctx->jc, &i, s->v) < 0) throw_pending(ctx);
	slot_set(ctx, s, JS_NewUint32(ctx->jc, (uint32_t)i));
	return (uint32_t)i;
}

const char *duk_to_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *out_len)
{
	slot_t *s = req_slot(ctx, idx);
	if (!JS_IsString(s->v) && !is_hidden_value(ctx, s->v)) {
		JSValue str = JS_ToString(ctx->jc, s->v);
		if (JS_IsException(str)) throw_pending(ctx);
		slot_set(ctx, s, str);
	}
	const char *r = slot_cstr(ctx, s, out_len);
	return r ? r : "";
}

const char *duk_to_string(duk_context *ctx, duk_idx_t idx)
{
	return duk_to_lstring(ctx, idx, NULL);
}

const char *duk_safe_to_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *out_len)
{
	slot_t *s = get_slot(ctx, idx);
	if (out_len) *out_len = 0;
	if (s == NULL) return NULL;
	if (!JS_IsString(s->v) && !is_hidden_value(ctx, s->v)) {
		JSValue str = JS_ToString(ctx->jc, s->v);
		if (JS_IsException(str)) {
			JSValue e = JS_GetException(ctx->jc);
			str = JS_ToString(ctx->jc, e);
			JS_FreeValue(ctx->jc, e);
			if (JS_IsException(str)) {
				JS_FreeValue(ctx->jc, JS_GetException(ctx->jc));
				str = JS_NewString(ctx->jc, "Error");
			}
		}
		slot_set(ctx, s, str);
	}
	const char *r = slot_cstr(ctx, s, out_len);
	return r ? r : "";
}

const char *duk_safe_to_string(duk_context *ctx, duk_idx_t idx)
{
	return duk_safe_to_lstring(ctx, idx, NULL);
}

const char *duk_safe_to_stacktrace(duk_context *ctx, duk_idx_t idx)
{
	slot_t *s = get_slot(ctx, idx);
	if (s == NULL) return NULL;
	if (JS_IsError(s->v)) {
		JSContext *jc = ctx->jc;
		JSValue msg = JS_ToString(jc, s->v);
		JSValue stack = JS_GetPropertyStr(jc, s->v, "stack");
		const char *m = JS_IsException(msg) ? NULL : JS_ToCString(jc, msg);
		const char *st = JS_IsString(stack) ? JS_ToCString(jc, stack) : NULL;
		char *buf = NULL;
		size_t n = (m ? strlen(m) : 5) + (st ? strlen(st) : 0) + 2;
		buf = malloc(n);
		if (buf != NULL) {
			snprintf(buf, n, "%s%s%s", m ? m : "Error", st ? "\n" : "", st ? st : "");
			slot_set(ctx, s, JS_NewString(jc, buf));
			free(buf);
		}
		if (m) JS_FreeCString(jc, m);
		if (st) JS_FreeCString(jc, st);
		if (JS_IsException(msg)) JS_FreeValue(jc, JS_GetException(jc));
		JS_FreeValue(jc, msg);
		JS_FreeValue(jc, stack);
	}
	return duk_safe_to_string(ctx, idx);
}

duk_bool_t duk_require_boolean(duk_context *ctx, duk_idx_t idx)
{
	if (!duk_is_boolean(ctx, idx)) throw_error(ctx, DUK_ERR_TYPE_ERROR, "boolean required");
	return duk_get_boolean(ctx, idx);
}

duk_int_t duk_require_int(duk_context *ctx, duk_idx_t idx)
{
	if (!duk_is_number(ctx, idx)) throw_error(ctx, DUK_ERR_TYPE_ERROR, "number required");
	return duk_get_int(ctx, idx);
}

duk_double_t duk_require_number(duk_context *ctx, duk_idx_t idx)
{
	if (!duk_is_number(ctx, idx)) throw_error(ctx, DUK_ERR_TYPE_ERROR, "number required");
	return duk_get_number(ctx, idx);
}

const char *duk_require_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *out_len)
{
	if (!duk_is_string(ctx, idx)) throw_error(ctx, DUK_ERR_TYPE_ERROR, "string required");
	return duk_get_lstring(ctx, idx, out_len);
}

const char *duk_require_string(duk_context *ctx, duk_idx_t idx)
{
	return duk_require_lstring(ctx, idx, NULL);
}

duk_bool_t duk_opt_boolean(duk_context *ctx, duk_idx_t idx, duk_bool_t def_value)
{
	int t = duk_get_type(ctx, idx);
	if (t == DUK_TYPE_NONE || t == DUK_TYPE_UNDEFINED) return def_value;
	return duk_require_boolean(ctx, idx);
}

/* ---- operations --------------------------------------------------------------- */

void duk_concat(duk_context *ctx, duk_idx_t count)
{
	if (count < 0 || ctx->top - count < ctx->base)
		throw_error(ctx, DUK_ERR_RANGE_ERROR, "duk_concat: stack underflow");
	size_t total = 0;
	for (int i = ctx->top - count; i < ctx->top; i++) {
		size_t l = 0;
		duk_to_lstring(ctx, i - ctx->base, &l);
		total += l;
	}
	char *buf = malloc(total + 1);
	if (buf == NULL) throw_error(ctx, DUK_ERR_ERROR, "out of memory");
	size_t at = 0;
	for (int i = ctx->top - count; i < ctx->top; i++) {
		size_t l = 0;
		const char *p = slot_cstr(ctx, &ctx->stack[i], &l);
		if (p) memcpy(buf + at, p, l);
		at += l;
	}
	set_top_abs(ctx, ctx->top - count);
	push_val(ctx, JS_NewStringLen(ctx->jc, buf, at));
	free(buf);
}

duk_bool_t duk_strict_equals(duk_context *ctx, duk_idx_t idx1, duk_idx_t idx2)
{
	slot_t *a = get_slot(ctx, idx1), *b = get_slot(ctx, idx2);
	if (a == NULL || b == NULL) return 0;
	return JS_IsStrictEqual(ctx->jc, a->v, b->v);
}

/* ---- calls ------------------------------------------------------------------------ */

/* Calls FUNC; a compiled program (DUK_COMPILE_EVAL) runs as a script.
 * Promise jobs run when the outermost call returns. */
static JSValue call_value(duk_context *c, JSValueConst func, JSValueConst this_val,
			  int argc, slot_t *args)
{
	duk_heap *h = c->heap;
	JSContext *jc = c->jc;
	JSValue argv_small[8];
	JSValue *argv = argc <= 8 ? argv_small : malloc(sizeof(JSValue) * (size_t)argc);
	JSValue r;

	if (argv == NULL) return JS_ThrowOutOfMemory(jc);
	for (int i = 0; i < argc; i++) argv[i] = args[i].v;
	h->depth++;
	if (JS_VALUE_GET_TAG(func) == JS_TAG_FUNCTION_BYTECODE)
		r = JS_EvalFunction(jc, JS_DupValue(jc, func));
	else
		r = JS_Call(jc, func, this_val, argc, argv);
	h->depth--;
	if (argv != argv_small) free(argv);
	if (h->depth == 0) {
		if (JS_IsException(r)) {
			JSValue e = JS_GetException(jc);
			run_jobs(h);
			JS_Throw(jc, e);
		} else {
			run_jobs(h);
		}
	}
	return r;
}

static duk_int_t do_call(duk_context *ctx, duk_idx_t nargs, bool method, bool protect)
{
	int fi = ctx->top - nargs - (method ? 2 : 1);
	if (nargs < 0 || fi < ctx->base) throw_error(ctx, DUK_ERR_RANGE_ERROR, "invalid call arguments");
	JSValue func = dup(ctx, ctx->stack[fi].v);
	JSValue this_val = method ? dup(ctx, ctx->stack[fi + 1].v) : JS_UNDEFINED;
	JSValue r = call_value(ctx, func, this_val, nargs, &ctx->stack[ctx->top - nargs]);
	freev(ctx, func);
	freev(ctx, this_val);
	set_top_abs(ctx, fi);
	if (JS_IsException(r)) {
		JSValue e = JS_GetException(ctx->jc);
		if (!protect) throw_value(ctx, e);
		push_val(ctx, e);
		return DUK_EXEC_ERROR;
	}
	push_val(ctx, r);
	return DUK_EXEC_SUCCESS;
}

void duk_call(duk_context *ctx, duk_idx_t nargs) { (void)do_call(ctx, nargs, false, false); }
duk_int_t duk_pcall(duk_context *ctx, duk_idx_t nargs) { return do_call(ctx, nargs, false, true); }
duk_int_t duk_pcall_method(duk_context *ctx, duk_idx_t nargs) { return do_call(ctx, nargs, true, true); }

duk_int_t duk_safe_call(duk_context *ctx, duk_safe_call_function func, void *udata,
			duk_idx_t nargs, duk_idx_t nrets)
{
	int bottom = ctx->top - nargs;
	int old_base = ctx->base;
	JSValue old_this = ctx->this_val;
	duk_int_t ret;
	catchpoint cp;

	if (nargs < 0 || bottom < ctx->base) throw_error(ctx, DUK_ERR_RANGE_ERROR, "invalid safe call arguments");
	ctx->base = bottom;
	cp.prev = g_catch;
	g_catch = &cp;
	if (setjmp(cp.jb) == 0) {
		duk_ret_t r = func(ctx, udata);
		g_catch = cp.prev;
		if (r < 0) {
			set_top_abs(ctx, bottom);
			push_val(ctx, new_error(ctx, -r, code_message(-r)));
			ret = DUK_EXEC_ERROR;
		} else {
			if (ctx->top < bottom) set_top_abs(ctx, bottom);
			int have = ctx->top - bottom;
			if (r > have) r = have;
			/* Keep the R results, moved down to BOTTOM. */
			int first = ctx->top - r;
			for (int i = bottom; i < first; i++) slot_free(ctx, &ctx->stack[i]);
			memmove(&ctx->stack[bottom], &ctx->stack[first], (size_t)r * sizeof(slot_t));
			ctx->top = bottom + r;
			ret = DUK_EXEC_SUCCESS;
		}
	} else {
		g_catch = cp.prev;
		set_top_abs(ctx, bottom);
		push_val(ctx, cp.value);
		ret = DUK_EXEC_ERROR;
	}
	set_top_abs(ctx, bottom + nrets);
	ctx->base = old_base;
	ctx->this_val = old_this;
	return ret;
}

static duk_int_t compile(duk_context *ctx, duk_uint_t flags, const char *src, size_t len,
			 const char *filename)
{
	bool function = (flags & DUK_COMPILE_FUNCTION) != 0;
	char *buf = malloc(len + 3);
	if (buf == NULL) {
		push_val(ctx, new_error(ctx, DUK_ERR_ERROR, "out of memory"));
		return DUK_EXEC_ERROR;
	}
	size_t n = 0;
	if (function) buf[n++] = '(';
	memcpy(buf + n, src, len);
	n += len;
	if (function) buf[n++] = ')';
	buf[n] = '\0';
	int eflags = JS_EVAL_TYPE_GLOBAL;
	if (flags & DUK_COMPILE_STRICT) eflags |= JS_EVAL_FLAG_STRICT;
	if (!function) eflags |= JS_EVAL_FLAG_COMPILE_ONLY;
	JSValue v = JS_Eval(ctx->jc, buf, n, filename ? filename : "input", eflags);
	free(buf);
	if (JS_IsException(v)) {
		push_val(ctx, JS_GetException(ctx->jc));
		return DUK_EXEC_ERROR;
	}
	push_val(ctx, v);
	return DUK_EXEC_SUCCESS;
}

duk_int_t duk_pcompile(duk_context *ctx, duk_uint_t flags)
{
	size_t len = 0;
	const char *src = duk_safe_to_lstring(ctx, -2, &len);
	const char *filename = duk_safe_to_string(ctx, -1);
	char *fn = strdup(filename ? filename : "input");
	char *s = malloc(len + 1);
	if (s == NULL || fn == NULL) {
		free(s);
		free(fn);
		duk_pop_2(ctx);
		push_val(ctx, new_error(ctx, DUK_ERR_ERROR, "out of memory"));
		return DUK_EXEC_ERROR;
	}
	memcpy(s, src, len);
	duk_pop_2(ctx);
	duk_int_t r = compile(ctx, flags, s, len, fn);
	free(s);
	free(fn);
	return r;
}

duk_int_t duk_pcompile_lstring_filename(duk_context *ctx, duk_uint_t flags, const char *src,
					duk_size_t len)
{
	const char *filename = duk_safe_to_string(ctx, -1);
	char *fn = strdup(filename ? filename : "input");
	duk_pop(ctx);
	duk_int_t r = compile(ctx, flags, src, len, fn);
	free(fn);
	return r;
}

duk_bool_t duk_is_constructor_call(duk_context *ctx)
{
	return ctx->ctor_call;
}

duk_ret_t duk_error(duk_context *ctx, duk_errcode_t err_code, const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	throw_error(ctx, err_code, buf);
}

void duk_throw(duk_context *ctx)
{
	JSValue v = dup(ctx, req_slot(ctx, -1)->v);
	duk_pop(ctx);
	throw_value(ctx, v);
}

