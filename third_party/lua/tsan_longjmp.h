/* Force-included into Lua in the ThreadSanitizer lane only (CMakeLists.txt):
 * TSan on macOS does not follow _longjmp, Lua's POSIX error jump, and crashed
 * after some thousands of caught errors. It follows setjmp/longjmp. */
#include <setjmp.h>
#define LUAI_THROW(L,c)   longjmp((c)->b, 1)
#define LUAI_TRY(L,c,a)   if (setjmp((c)->b) == 0) { a }
#define luai_jmpbuf       jmp_buf
