# Changes to Lua made by the engine

Lua is in the repository itself, so these are plain edits, each marked
`ENGINE CHANGE (WO-108)`. Keep them when Lua is updated.

**Interrupts**: a script that runs too long can be stopped from another thread.
- `src/linterrupt.h`, `src/linterrupt.c`: new. The flag and the handler.
- `src/lua.h`: `lua_requestinterrupt`, `lua_setinterrupthandler`.
- `src/lvm.c`: `updatetrap` and the start of a function also look at the flag.
- `src/ldebug.c`: `luaG_traceexec` runs the handler.
- `src/lstrlib.c` (`match`, `lmemfind`, `str_rep`) and `src/ltablib.c` (`tinsert`, `tremove`,
  `tmove`, `addfield`, `sort_comp`): the library loops that can run for ever in C.

**No ephemerons**: a table whose keys alone are weak (`__mode = "k"`) is kept as
a strong table. Settling a chain of ephemerons is quadratic, and it runs in the
collector's atomic step, which no interrupt reaches, so one script froze the game
for as long as it liked and the time limit stopped whichever script ran next
(BUG-0166). Weak values (`"v"`) and all-weak tables (`"kv"`) are as
Lua has them; neither settles anything.
- `src/lgc.c`: `traversetable`.
