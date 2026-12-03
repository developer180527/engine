/* ENGINE FILE (WO-108; ENGINE_CHANGES.md): the interrupt flag. */
#ifndef linterrupt_h
#define linterrupt_h
#include "lua.h"
extern volatile int luai_interruptflag;
#if defined(__GNUC__) || defined(__clang__)
#define luai_interrupted()	(__atomic_load_n(&luai_interruptflag, __ATOMIC_RELAXED))
#define luai_setinterrupted(v)	(__atomic_store_n(&luai_interruptflag, (v), __ATOMIC_RELAXED))
#else	/* MSVC: an aligned volatile int is read and written whole */
#define luai_interrupted()	(luai_interruptflag)
#define luai_setinterrupted(v)	(luai_interruptflag = (v))
#endif
void luai_runinterrupt (lua_State *L);
#define luai_checkinterrupt(L)	((void)(luai_interrupted() && (luai_runinterrupt(L), 0)))
#endif
