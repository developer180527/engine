/* ENGINE FILE (WO-108; ENGINE_CHANGES.md): the interrupt flag. */
#define linterrupt_c
#define LUA_CORE
#include "lprefix.h"
#include "linterrupt.h"

volatile int luai_interruptflag = 0;
static lua_InterruptHandler handler = 0;   /* set once, before any script runs */

LUA_API void lua_requestinterrupt (int on) { luai_setinterrupted(on); }
LUA_API void lua_setinterrupthandler (lua_InterruptHandler f) { handler = f; }
void luai_runinterrupt (lua_State *L) { if (handler) handler(L); }
