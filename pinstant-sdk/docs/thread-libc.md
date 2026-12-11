# Thread-aware allocation and errno

Link `pinthread` in build.libs and call
`pin_thread_libc_init(threads)` on the main context before creating workers.
The function requires PTH1 minor 2 and returns PIN_E_NOSYS on older kernels.
Repeated initialization with the same table is harmless; a different provider
or an already-installed libc hook table is refused. This is process-lifetime
setup, not a toggle to change while workers run.

The SDK allocator serializes its metadata even without a thread provider.
With this setup, contention blocks through PTH1 word waits/wakes rather than
spinning continuously. Allocator initialization remains a startup operation:
libpin's normal entry does it before constructors; custom entries must call
libc_heap_init on a valid heap before starting workers. Do not reinitialize a
heap while allocations or workers exist.

malloc, free, calloc, realloc, aligned_alloc and posix_memalign share this
allocator. Overflow is rejected; failed realloc preserves its input allocation
and contents. Aligned allocations can be passed to free/realloc. posix_memalign
returns its error number, preserves errno and leaves the output pointer unchanged
on failure. Heap accounting reads are synchronized. Large realloc data copies
do not hold the allocator metadata lock.

errno is now the standard lvalue macro over __errno_location(). The legacy
`int errno` data symbol remains for old single-threaded objects. Without an
installed provider the accessor returns that symbol, preserving the old path.
After initialization, newly compiled SDK code gets an independent errno cell
for each context. The main context's previous errno is retained; a reused worker
slot starts at zero when its generation changes. Old precompiled code that
directly references the legacy data symbol must be rebuilt for this behavior.

PTH1 minor 2 appends context_index at byte 104, preserving the complete minor-0
and minor-1 prefixes. The index is a dense cache slot, not a CPU number or a
permanent thread ID. Pair it with current()'s generation handle before reusing
cached state. The SDK provider uses private storage keyed this way and never
changes the application's explicit TLS pointer.

The libc installs one immutable hook-vtable pointer with release/acquire
publication, so a waiter cannot observe only half the wait/wake setup. The errno
callback neither allocates nor waits, allowing allocation failures to report
errors without recursively entering the heap. The table and its code must
outlive all contexts. Hooks are internal integration points; applications
normally use pin_thread_libc_init.

This supports allocation and errno only. It does not make stdio, shared file
handles, rand, strtok, or ordinary kernel ABI calls worker-safe. It does not
enable compiler-generated ELF TLS, preemption, managed GC or exception handling.

Host validation compiles the real SDK sources with SDK headers, instruments
them with ASan/UBSan, prefixes only their symbols, and runs them alongside the
host libc. It checks 32,000 allocation cycles before hooks, then 96,000 cycles
over 12 reused batches of eight contexts with allocation/zeroing/realloc data
checks, alignment, errno isolation, overflow and OOM preservation. The entire
arena can be allocated after coalescing. Existing single-thread libc tests pass.
The companion native diagnostic links the same allocator/provider sources;
its hardware outcome is recorded separately in kni-pinstant.
