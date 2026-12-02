/* cx.h - Modern C11/C23 Exception + RAII Defer Library (Linux / GCC & Clang)
 *
 * Define CX_IMPLEMENTATION in exactly one .c file before including "cx.h".
 * Optional defines:
 *   CX_NO_SHORT_NAMES    - only expose CX_* prefixed macros
 *   CX_USE_BUILTIN_SETJMP - use __builtin_setjmp/longjmp instead of sigsetjmp
 *   CX_MSG_MAX           - max exception message size (default 256)
 */
#ifndef CX_H
#define CX_H

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef CX_MSG_MAX
#define CX_MSG_MAX 256
#endif

/* ---- Jump backend selection ---- */
#if defined(CX_USE_BUILTIN_SETJMP)
    typedef intptr_t cx_jmpbuf_t[5];
    #define CX_SETJMP(buf)       __builtin_setjmp(buf)
    #define CX_LONGJMP(buf, val) __builtin_longjmp((buf), 1)
#elif (defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200112L) || \
      defined(_XOPEN_SOURCE) || defined(_GNU_SOURCE) || \
      (defined(__unix__) && !defined(__STRICT_ANSI__))
    typedef sigjmp_buf cx_jmpbuf_t;
    #define CX_SETJMP(buf)       sigsetjmp((buf), 0) /* 0 = no signal mask syscall */
    #define CX_LONGJMP(buf, val) siglongjmp((buf), (val))
#else
    typedef jmp_buf cx_jmpbuf_t;
    #define CX_SETJMP(buf)       setjmp(buf)
    #define CX_LONGJMP(buf, val) longjmp((buf), (val))
#endif

/* ---- Types ---- */
typedef struct cx_exception {
    int code;
    int sys_errno;
    const char *type_name;
    const char *file;
    const char *func;
    int line;
    void *data;
    void (*data_free)(void *);
    char msg[CX_MSG_MAX];
} cx_exception_t;

typedef void (*cx_defer_fn)(void *arg);
typedef void (*cx_terminate_fn)(const cx_exception_t *ex);

enum cx_node_kind {
    CX_NODE_FRAME = 1,
    CX_NODE_DEFER = 2,
};

enum cx_frame_state {
    CX_ST_TRY = 0,
    CX_ST_THROWN = 1,
    CX_ST_CATCH = 2,
    CX_ST_RETHROW = 3,
    CX_ST_FINALLY = 4,
};

struct cx_node {
    struct cx_node *prev;
    enum cx_node_kind kind;
};

struct cx_defer {
    struct cx_node node;
    cx_defer_fn fn;
    void *arg;
    volatile bool active;
};

struct cx_frame {
    struct cx_node node;
    cx_jmpbuf_t jmp;
    volatile enum cx_frame_state state;
    volatile bool active;
    volatile bool pending_rethrow;
    cx_exception_t caught_ex;
};

/* ---- Public API ---- */
void cx_push_node(struct cx_node *n);
void cx_defer_cleanup(struct cx_defer *d);
void cx_frame_cleanup(struct cx_frame *f);
void cx_frame_end(struct cx_frame *f);
bool cx_catch_accept(struct cx_frame *f);
const cx_exception_t *cx_inflight_ptr(void);

__attribute__((noinline, noreturn))
void cx_throw_simple(int code, const char *type_name,
                     const char *file, int line, const char *func);

__attribute__((noinline, noreturn, format(printf, 6, 7)))
void cx_throw_fmt(int code, const char *type_name,
                  const char *file, int line, const char *func,
                  const char *fmt, ...);

__attribute__((noinline, noreturn, format(printf, 6, 7)))
void cx_throw_errno_fmt(int code, const char *type_name,
                        const char *file, int line, const char *func,
                        const char *fmt, ...);

__attribute__((noinline, noreturn, format(printf, 8, 9)))
void cx_throw_payload_fmt(int code, const char *type_name,
                          void *data, void (*data_free)(void *),
                          const char *file, int line, const char *func,
                          const char *fmt, ...);

__attribute__((noinline, noreturn))
void cx_rethrow_at(const char *file, int line, const char *func);

void cx_set_terminate_handler(cx_terminate_fn fn);

/* Optional Linux synchronous fault trapping (SIGSEGV, SIGFPE, SIGBUS, SIGILL) */
#if defined(__linux__) || defined(__unix__)
void cx_install_signal_traps(int segv_code, int fpe_code, int bus_code, int ill_code);
#endif

/* ---- Built-in defer helpers (UBSan / -Wcast-function-type clean) ---- */
static inline void cx_defer_free_ptr(void *pp) {
    void **p = (void **)pp;
    free(*p);
    *p = NULL;
}

static inline void cx_defer_fclose_ptr(void *fp_ptr) {
    FILE **fp = (FILE **)fp_ptr;
    if (*fp) {
        fclose(*fp);
        *fp = NULL;
    }
}

/* ---- Macro internals ---- */
#define CX_CAT_(a, b) a##b
#define CX_CAT(a, b)  CX_CAT_(a, b)
#ifdef __COUNTER__
    #define CX_UNIQUE(p) CX_CAT(p, __COUNTER__)
#else
    #define CX_UNIQUE(p) CX_CAT(p, __LINE__)
#endif

#define CX_HAS_ARGS_(_1,_2,_3,_4,_5,_6,_7,_8,_9,_10,_11,_12,_13,_14,_15,_16, N, ...) N
#define CX_HAS_ARGS(...) \
    CX_HAS_ARGS_(__VA_ARGS__, N,N,N,N,N,N,N,N,N,N,N,N,N,N,N, 1, 0)

#define CX_NARG_(_1, _2, _3, _4, N, ...) N
#define CX_NARG(...) CX_NARG_(__VA_ARGS__, 4, 3, 2, 1, 0)

/* ---- TRY / CATCH / FINALLY / END_TRY ---- */
/* Note: Plain `{ ... }` instead of `for`/`do` preserves `break`/`continue` in loops. */
#define CX_TRY \
    { \
        _Pragma("GCC diagnostic push") \
        _Pragma("GCC diagnostic ignored \"-Wshadow\"") \
        struct cx_frame _cx_f __attribute__((cleanup(cx_frame_cleanup))) = { \
            .node = { .prev = NULL, .kind = CX_NODE_FRAME }, \
            .state = CX_ST_TRY, \
            .active = true, \
            .pending_rethrow = false, \
        }; \
        _Pragma("GCC diagnostic pop") \
        cx_push_node(&_cx_f.node); \
        if (CX_SETJMP(_cx_f.jmp) == 0) {

#define CX_CATCH_1(_cx_code) \
        } else if (_cx_f.state == CX_ST_THROWN && \
                   cx_inflight_ptr()->code == (_cx_code) && \
                   cx_catch_accept(&_cx_f)) {

#define CX_CATCH_2(_cx_code, _cx_err) \
        } else if (_cx_f.state == CX_ST_THROWN && \
                   cx_inflight_ptr()->code == (_cx_code) && \
                   cx_catch_accept(&_cx_f)) { \
            const cx_exception_t *const _cx_err = &_cx_f.caught_ex; \
            (void)_cx_err;

#define CX_CATCH_DISPATCH_(n, ...) CX_CAT(CX_CATCH_, n)(__VA_ARGS__)
#define CX_CATCH(...) CX_CATCH_DISPATCH_(CX_NARG(__VA_ARGS__), __VA_ARGS__)

#define CX_CATCH_IF(_cx_cond, _cx_err) \
        } else if (_cx_f.state == CX_ST_THROWN && (_cx_cond) && cx_catch_accept(&_cx_f)) { \
            const cx_exception_t *const _cx_err = &_cx_f.caught_ex; \
            (void)_cx_err;

#define CX_CATCH_ALL(_cx_err) \
        } else if (_cx_f.state == CX_ST_THROWN && cx_catch_accept(&_cx_f)) { \
            const cx_exception_t *const _cx_err = &_cx_f.caught_ex; \
            (void)_cx_err;

#define CX_CATCH_ANY \
        } else if (_cx_f.state == CX_ST_THROWN && cx_catch_accept(&_cx_f)) {

#define CX_FINALLY \
        } \
        _cx_f.state = CX_ST_FINALLY; \
        {

#define CX_END_TRY \
        } \
        cx_frame_end(&_cx_f); \
    }

/* ---- THROW / RETHROW ---- */
#define CX_THROW_1(_cx_code) \
    cx_throw_simple((_cx_code), #_cx_code, __FILE__, __LINE__, __func__)
#define CX_THROW_N(_cx_code, ...) \
    cx_throw_fmt((_cx_code), #_cx_code, __FILE__, __LINE__, __func__, __VA_ARGS__)
#define CX_THROW_DISP_(tag, ...) CX_CAT(CX_THROW_, tag)(__VA_ARGS__)
#define CX_THROW(...) CX_THROW_DISP_(CX_HAS_ARGS(__VA_ARGS__), __VA_ARGS__)

#define CX_THROW_ERRNO(_cx_code, ...) \
    cx_throw_errno_fmt((_cx_code), #_cx_code, __FILE__, __LINE__, __func__, __VA_ARGS__)

#define CX_THROW_PAYLOAD(_cx_code, _cx_data, _cx_dtor, ...) \
    cx_throw_payload_fmt((_cx_code), #_cx_code, (_cx_data), (_cx_dtor), \
                         __FILE__, __LINE__, __func__, __VA_ARGS__)

#define CX_RETHROW() \
    cx_rethrow_at(__FILE__, __LINE__, __func__)

/* ---- DEFER (runs on normal scope exit, return/break, AND exception unwind) ---- */
#define CX_DEFER_IMPL_(var, fn_expr, arg_expr) \
    struct cx_defer var __attribute__((cleanup(cx_defer_cleanup))) = { \
        .node = { .prev = NULL, .kind = CX_NODE_DEFER }, \
        .fn = (fn_expr), \
        .arg = (arg_expr), \
        .active = true, \
    }; \
    cx_push_node(&var.node)

#define CX_DEFER(fn, arg)    CX_DEFER_IMPL_(CX_UNIQUE(_cx_def_), (fn), (arg))
#define CX_DEFER_FREE(ptr)   CX_DEFER(cx_defer_free_ptr, &(ptr))
#define CX_DEFER_FCLOSE(fp)  CX_DEFER(cx_defer_fclose_ptr, &(fp))

/* ---- Optional C++-like short names ---- */
#ifndef CX_NO_SHORT_NAMES
    #define TRY           CX_TRY
    #define CATCH(...)    CX_CATCH(__VA_ARGS__)
    #define CATCH_IF      CX_CATCH_IF
    #define CATCH_ALL     CX_CATCH_ALL
    #define CATCH_ANY     CX_CATCH_ANY
    #define FINALLY       CX_FINALLY
    #define END_TRY       CX_END_TRY
    #define THROW(...)    CX_THROW(__VA_ARGS__)
    #define THROW_ERRNO   CX_THROW_ERRNO
    #define THROW_PAYLOAD CX_THROW_PAYLOAD
    #define RETHROW       CX_RETHROW
    #define DEFER         CX_DEFER
    #define DEFER_FREE    CX_DEFER_FREE
    #define DEFER_FCLOSE  CX_DEFER_FCLOSE
#endif

/* ============================================================================
 * Implementation
 * ========================================================================== */
#ifdef CX_IMPLEMENTATION

#if defined(__linux__)
#include <execinfo.h>
#include <signal.h>
#include <unistd.h>
#endif

static _Thread_local struct {
    struct cx_node *top;
    cx_exception_t inflight;
} cx_tls;

static cx_terminate_fn cx_terminate_cb = NULL;

static void cx_ex_destroy(cx_exception_t *ex) {
    if (ex->data_free) {
        ex->data_free(ex->data);
    }
    memset(ex, 0, sizeof(*ex));
}

static void cx_default_terminate(const cx_exception_t *ex) {
    fprintf(stderr,
            "\n[CX] Uncaught exception %d (%s) at %s:%d (%s)\n"
            "     Message: %s\n",
            ex->code,
            ex->type_name ? ex->type_name : "unknown",
            ex->file ? ex->file : "?",
            ex->line,
            ex->func ? ex->func : "?",
            ex->msg[0] ? ex->msg : "(none)");
#if defined(__linux__) && defined(__GLIBC__)
    void *bt[32];
    int n = backtrace(bt, 32);
    if (n > 0) {
        fprintf(stderr, "     Backtrace:\n");
        backtrace_symbols_fd(bt, n, STDERR_FILENO);
    }
#endif
    abort();
}

__attribute__((noreturn))
static void cx_terminate(const cx_exception_t *ex) {
    if (cx_terminate_cb) {
        cx_terminate_cb(ex);
    }
    cx_default_terminate(ex);
    abort();
}

void cx_set_terminate_handler(cx_terminate_fn fn) {
    cx_terminate_cb = fn;
}

void cx_push_node(struct cx_node *n) {
    n->prev = cx_tls.top;
    cx_tls.top = n;
}

const cx_exception_t *cx_inflight_ptr(void) {
    return &cx_tls.inflight;
}

bool cx_catch_accept(struct cx_frame *f) {
    f->state = CX_ST_CATCH;
    f->pending_rethrow = false;
    f->caught_ex = cx_tls.inflight;
    memset(&cx_tls.inflight, 0, sizeof(cx_tls.inflight));
    return true;
}

void cx_defer_cleanup(struct cx_defer *d) {
    if (!d->active) {
        return;
    }
    d->active = false;
    if (cx_tls.top == &d->node) {
        cx_tls.top = d->node.prev;
    } else {
        struct cx_node **pp = &cx_tls.top;
        while (*pp && *pp != &d->node) {
            pp = &(*pp)->prev;
        }
        if (*pp == &d->node) {
            *pp = d->node.prev;
        }
    }
    if (d->fn) {
        d->fn(d->arg);
    }
}

static void cx_unlink_frame(struct cx_frame *f) {
    while (cx_tls.top) {
        struct cx_node *n = cx_tls.top;
        cx_tls.top = n->prev;
        if (n == &f->node) {
            break;
        }
        if (n->kind == CX_NODE_DEFER) {
            struct cx_defer *d = (struct cx_defer *)n;
            if (d->active) {
                d->active = false;
                if (d->fn) {
                    d->fn(d->arg);
                }
            }
        } else if (n->kind == CX_NODE_FRAME) {
            struct cx_frame *inner = (struct cx_frame *)n;
            inner->active = false;
            cx_ex_destroy(&inner->caught_ex);
        }
    }
}

__attribute__((noinline, noreturn))
static void cx_unwind_and_jump(void) {
    while (cx_tls.top) {
        struct cx_node *n = cx_tls.top;
        if (n->kind == CX_NODE_DEFER) {
            struct cx_defer *d = (struct cx_defer *)n;
            cx_tls.top = n->prev;
            if (d->active) {
                d->active = false;
                if (d->fn) {
                    d->fn(d->arg);
                }
            }
        } else if (n->kind == CX_NODE_FRAME) {
            struct cx_frame *f = (struct cx_frame *)n;
            if (f->state == CX_ST_TRY) {
                f->state = CX_ST_THROWN;
                f->pending_rethrow = true;
                CX_LONGJMP(f->jmp, 1);
            } else if (f->state == CX_ST_CATCH) {
                cx_ex_destroy(&f->caught_ex);
                f->state = CX_ST_RETHROW;
                f->pending_rethrow = true;
                CX_LONGJMP(f->jmp, 1);
            } else {
                cx_tls.top = n->prev;
                f->active = false;
                cx_ex_destroy(&f->caught_ex);
            }
        }
    }
    cx_terminate(&cx_tls.inflight);
}

void cx_frame_cleanup(struct cx_frame *f) {
    if (!f->active) {
        return;
    }
    f->active = false;
    cx_unlink_frame(f);
    cx_ex_destroy(&f->caught_ex);
    if (f->pending_rethrow) {
        cx_ex_destroy(&cx_tls.inflight);
    }
}

void cx_frame_end(struct cx_frame *f) {
    if (!f->active) {
        return;
    }
    bool rethrow = f->pending_rethrow;
    f->active = false;
    cx_unlink_frame(f);
    cx_ex_destroy(&f->caught_ex);
    if (rethrow) {
        cx_unwind_and_jump();
    }
}

static void cx_populate_v(int code, int sys_err, const char *type_name,
                          void *data, void (*data_free)(void *),
                          const char *file, int line, const char *func,
                          const char *fmt, va_list ap) {
    cx_ex_destroy(&cx_tls.inflight);
    cx_tls.inflight.code = code;
    cx_tls.inflight.sys_errno = sys_err;
    cx_tls.inflight.type_name = type_name;
    cx_tls.inflight.file = file;
    cx_tls.inflight.line = line;
    cx_tls.inflight.func = func;
    cx_tls.inflight.data = data;
    cx_tls.inflight.data_free = data_free;
    if (fmt) {
        vsnprintf(cx_tls.inflight.msg, sizeof(cx_tls.inflight.msg), fmt, ap);
    }
}

void cx_throw_simple(int code, const char *type_name,
                     const char *file, int line, const char *func) {
    cx_ex_destroy(&cx_tls.inflight);
    cx_tls.inflight.code = code;
    cx_tls.inflight.type_name = type_name;
    cx_tls.inflight.file = file;
    cx_tls.inflight.line = line;
    cx_tls.inflight.func = func;
    cx_unwind_and_jump();
}

void cx_throw_fmt(int code, const char *type_name,
                  const char *file, int line, const char *func,
                  const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    cx_populate_v(code, 0, type_name, NULL, NULL, file, line, func, fmt, ap);
    va_end(ap);
    cx_unwind_and_jump();
}

void cx_throw_errno_fmt(int code, const char *type_name,
                        const char *file, int line, const char *func,
                        const char *fmt, ...) {
    int err = errno;
    va_list ap;
    va_start(ap, fmt);
    cx_populate_v(code, err, type_name, NULL, NULL, file, line, func, fmt, ap);
    va_end(ap);

    size_t len = strlen(cx_tls.inflight.msg);
    if (len + 4 < sizeof(cx_tls.inflight.msg)) {
        snprintf(cx_tls.inflight.msg + len, sizeof(cx_tls.inflight.msg) - len,
                 "%s%s", len ? ": " : "", strerror(err));
    }
    cx_unwind_and_jump();
}

void cx_throw_payload_fmt(int code, const char *type_name,
                          void *data, void (*data_free)(void *),
                          const char *file, int line, const char *func,
                          const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    cx_populate_v(code, 0, type_name, data, data_free, file, line, func, fmt, ap);
    va_end(ap);
    cx_unwind_and_jump();
}

void cx_rethrow_at(const char *file, int line, const char *func) {
    struct cx_node *n = cx_tls.top;
    while (n && n->kind != CX_NODE_FRAME) {
        n = n->prev;
    }
    if (n) {
        struct cx_frame *f = (struct cx_frame *)n;
        if (f->state == CX_ST_CATCH) {
            cx_ex_destroy(&cx_tls.inflight);
            cx_tls.inflight = f->caught_ex;
            memset(&f->caught_ex, 0, sizeof(f->caught_ex));
            cx_unwind_and_jump();
        } else if (f->state == CX_ST_FINALLY && f->pending_rethrow) {
            cx_unwind_and_jump();
        }
    }
    cx_throw_fmt(-1, "CX_INVALID_RETHROW", file, line, func,
                 "RETHROW() called with no active exception");
}

/* ---- Optional Linux synchronous signal trapping ---- */
#if defined(__linux__) || defined(__unix__)
static int cx_sig_codes[4]; /* SEGV, FPE, BUS, ILL */

static void cx_signal_handler(int sig, siginfo_t *si, void *ucontext) {
    (void)ucontext;
    /* Only convert to an exception if this thread is inside a TRY block */
    if (!cx_tls.top) {
        signal(sig, SIG_DFL);
        raise(sig);
        return;
    }

    int code = 0;
    const char *name = "SIGNAL";
    if (sig == SIGSEGV)      { code = cx_sig_codes[0]; name = "SIGSEGV"; }
    else if (sig == SIGFPE)  { code = cx_sig_codes[1]; name = "SIGFPE"; }
    else if (sig == SIGBUS)  { code = cx_sig_codes[2]; name = "SIGBUS"; }
    else if (sig == SIGILL)  { code = cx_sig_codes[3]; name = "SIGILL"; }

    /* Avoid non-async-signal-safe functions like snprintf/free here */
    cx_tls.inflight.code = code;
    cx_tls.inflight.sys_errno = 0;
    cx_tls.inflight.type_name = name;
    cx_tls.inflight.file = "<signal>";
    cx_tls.inflight.line = sig;
    cx_tls.inflight.func = "<fault>";
    cx_tls.inflight.data = si ? si->si_addr : NULL;
    cx_tls.inflight.data_free = NULL;
    strncpy(cx_tls.inflight.msg, name, sizeof(cx_tls.inflight.msg) - 1);
    cx_tls.inflight.msg[sizeof(cx_tls.inflight.msg) - 1] = '\0';

    cx_unwind_and_jump();
}

void cx_install_signal_traps(int segv_code, int fpe_code, int bus_code, int ill_code) {
    cx_sig_codes[0] = segv_code;
    cx_sig_codes[1] = fpe_code;
    cx_sig_codes[2] = bus_code;
    cx_sig_codes[3] = ill_code;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = cx_signal_handler;
    sigemptyset(&sa.sa_mask);
    /* SA_NODEFER keeps the signal unmasked so sigsetjmp(buf, 0) works without syscalls */
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;

    if (segv_code) sigaction(SIGSEGV, &sa, NULL);
    if (fpe_code)  sigaction(SIGFPE,  &sa, NULL);
    if (bus_code)  sigaction(SIGBUS,  &sa, NULL);
    if (ill_code)  sigaction(SIGILL,  &sa, NULL);
}
#endif /* __linux__ || __unix__ */

#endif /* CX_IMPLEMENTATION */
#endif /* CX_H */
