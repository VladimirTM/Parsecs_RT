/* Minimal newlib <reent.h> for the host syntax check (make syntax) only. */
#ifndef SYNTAX_STUB_REENT_H
#define SYNTAX_STUB_REENT_H
struct _reent { int _errno; };
#define _REENT_INIT_PTR(p) ((void)(p))
#define _reclaim_reent(p) ((void)(p))
extern struct _reent *_impure_ptr;
#endif
