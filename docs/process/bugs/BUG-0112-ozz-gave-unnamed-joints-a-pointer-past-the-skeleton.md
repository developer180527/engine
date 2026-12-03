## BUG-0112 — a skeleton archive with fewer names than joints gave the leftover joints a pointer past ozz's allocation
- found:     2026-12-03
- status:    fixed
- class:     memory
- where:     third_party/patches/ozz-animation__no-asserts-on-untrusted-archive-input.patch, third_party/ozz-animation/src/animation/runtime/skeleton.cc
- symptom:   a whole skeleton archive, digest matching, whose name chars hold fewer NULs than there are joints: `decodeCookedSkeleton` compares every bone's name with every joint's (`std::string == char*`, a strlen) and reads past the end of the skeleton's allocation. ASan: heap-buffer-overflow at cooked_skin.h:155, 0 bytes after the 230-byte region from `ozz::animation::Skeleton::Allocate`. Without ASan, a read of whatever follows the block.
- cause:     the patch's bounded name walk (BUG-0106's follow-up) stopped the strlen from running off the buffer, but after a name ending at the buffer's last byte it stepped `cursor` to one past it and gave that pointer to every remaining joint. The chars are the last region of `Skeleton::Allocate`'s block, so one past them is past the block. The early refusal (fewer chars than joints) does not fire: three joints named "b0xb1xb2" have 9 chars. No read comes up short, so `GuardedStream` accepts it, and mesh v6's digest is integrity, not authentication: a cooker signs what it wrote.
- fix:       a joint is never given a pointer past the last char: once the walk reaches the forced NUL at `last`, the remaining joints name that NUL (the empty string).
- pinned-by: tests/cooked_skin_truncation_test.cpp
- lane:      unit (and ASan)
- proof:     the new section of `cooked_skin_truncation_test` ("names with fewer NULs than joints leave no joint naming memory past the names buffer") fails in Debug before the fix, and ASan reports the heap-buffer-overflow above. After, it passes in the Debug and ASan builds.

**Why nothing caught it.** The truncation test cuts archives short; every cut it
makes either comes up short or is refused for too few chars. This input is whole
and long enough, so only a crafted names region reaches the last-joint path.
Found by reading the patch's walk during the review of 67bb388..52f37b6.
