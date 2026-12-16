# Changes to Lua made by the engine

Lua is in the repository itself, so these are plain edits, each marked
`ENGINE CHANGE (WO-108)` or `(WO-143)`. Keep them when Lua is updated.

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

**Guarded tables**: a table scripts cannot change, for what every script shares
(WO-108). `lua_guardtable` sets a bit in the table's flags; every write to it,
raw or not, from Lua or C, is refused, unless its metatable has a `__guard`
table without the key, when it is made. Its metatable cannot be changed. Reads
take the usual path, so they cost nothing; a write anywhere tests one more bit
(1 % on a loop of table writes). A write to a guarded table with a `__guard`
(a script's own global) looks the key up there: about 3 ns more a write, 2.2
times as long on a loop of global writes alone. A key already in the table is
written in place, and `__guard` is kept with the tag-method names (BUG-0176).
- `src/lobject.h`: `BITGUARD` (bit 6 of `Table.flags`, unused by Lua), `isguarded`.
- `src/lvm.h`: `luaV_fastset`, `luaV_fastseti`: `luaV_fastget` that a guarded table never passes.
- `src/lvm.c`: `luaV_guardedset`; `luaV_finishset` sends guarded tables there; `OP_SETTABUP`,
  `OP_SETTABLE`, `OP_SETI`, `OP_SETFIELD` use the set tracks.
- `src/ltm.h`, `src/ltm.c`: `TM_GUARD`, the name `__guard` made once with the others.
- `src/lapi.c`: `lua_guardtable`; `auxsetstr`, `lua_settable`, `lua_seti` use the set tracks;
  `aux_rawset` and `lua_rawseti` check the guard; `lua_setmetatable` refuses a guarded table.
- `src/lua.h`: `lua_guardtable`.

**The same run in every process** (WO-143, BUG-0305): nothing a script can see comes
from a clock or an address. Cost: about 1 ns per table, closure, userdata or coroutine made.
- `src/lua.h`, `src/lstate.c`: `lua_newstate` takes a seed (as Lua 5.5's does), and `luai_makeseed`
  is gone; `lua_nextseed` draws from it. `luaL_newstate` uses 0.
- `src/lmathlib.c` (`randseed`), `src/ltablib.c` (`l_randomizePivot`): draw from `lua_nextseed`.
- `src/lobject.h`, `src/lstate.h`: each table, closure, userdata and coroutine has an `id`, in the
  order made (set in `ltable.c`, `lfunc.c`, `lstring.c`, `lstate.c`).
- `src/ltable.c`: `mainpositionTV` hashes those by id, and puts all C functions in one chain.
- `src/lapi.c`: `lua_identity`; `src/lauxlib.c` (`luaL_tolstring`) and `src/lstrlib.c` (`%p`) show it.
- `src/lstring.c`: `luaS_new` does not cache long strings: a hit is by address and saves an
  allocation, which moved the collector's timing, and a weak table shows that.

## The ThreadSanitizer lane's error jump (2026-12-05)

No source change. In a `-DENGINE_SANITIZE=thread` build, `tsan_longjmp.h` is force-included
(`CMakeLists.txt`) so Lua raises errors with `setjmp`/`longjmp` instead of `_setjmp`/`_longjmp`:
TSan on macOS does not follow `_longjmp`, and a script that caught some thousands of errors
(`pcall(error, "x")` in a loop) crashed TSan's own runtime. Other builds are unchanged.
