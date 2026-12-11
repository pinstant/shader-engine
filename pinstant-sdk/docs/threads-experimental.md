# Native cooperative thread extension

The provider is available by default in SMP stage-2 kernels (USE_SMP>=2), without
a separate threading feature flag. Games choose when to create contexts. Kernels
without the required core-management support return NULL. A test boot hook is
separate and remains disabled in normal firmware.

Include pinstant/pin_threads.h and request boot->get_abi(PIN_THREADS_ABI,
sizeof(struct pin_threads_api)), casting the result to that table type. Validate
major, minor and size. PTH1 (0x50544831) is an extension-discovery namespace, not
an ELF ABI major. ELF notes still declare ordinary v1; its table is unchanged.

Minor 5 appends worker-only `gpu_wait(fence, timeout_us)` and the
`PIN_THREAD_GPU_WAIT` capability. It cooperatively sleeps until the owner's
fence completes, times out, or a lifecycle request intervenes. Zero timeout
polls; UINT64_MAX waits indefinitely. The OS closes the poll-to-sleep race
with a completion epoch and wakes only registered GPU sleepers. Pause,
resume and cancellation retain their normal checkpoints. Main callers use
the ordinary GPU ABI instead.

For compatibility, if requesting the full table returns NULL, request its
minor-4 prefix with `offsetof(struct pin_threads_api, gpu_wait)`. The Vulkan
platform adapter does this automatically. Check minor >= 5, the returned
size through gpu_wait, and its function pointer before using event waits;
otherwise retain minor-4 polling. Do not read the appended field from an
older table.

Minor 1 appends clock_us at byte 96. The minor-0 prefix remains unchanged. The
clock is raw monotonic microseconds, safe on workers, independent of the app's
pause offset. Capabilities now report PIN_THREAD_MULTIPLEXED and up to 16 logical
worker contexts sharing the two available worker cores, rather than requiring
one physical core per context. Cooperative scheduling and explicit TLS remain
explicit capability flags.

Minor 2 appends context_index at byte 104. It returns a dense logical context
slot (main=0, workers=1..max_workers), or UINT32_MAX if invalid. A slot may be
reused after a context ends: use current()'s generation to distinguish lifetimes.
This supports the SDK's thread-aware allocator/errno provider without taking
over the application's explicit TLS. See thread-libc.md.

The main game context creates and joins workers. Supply a 16-byte aligned heap
stack of at least 16 KB, retained until successful join or app teardown. Live or
unjoined stacks cannot overlap. Handles contain generations, and stale/already
joined handles are rejected. Creation can return PIN_E_BUSY during boot self-tests
or pool exhaustion. Worker functions return an int or call exit. Completion is
published only after leaving the caller's stack. FPCR/FPSR are preserved across
native context switches. Worker-side create/join is not provided yet.

Workers may use this extension, atomics, owned memory and pin_thread_sync.h.
They must not call ordinary ABI/libpin services or unprotected libc facilities.
Allocation and errno are worker-safe after pin_thread_libc_init; stdio, file
handles and other global-state facilities remain restricted. TLS selects a caller-owned pointer,
not a compiler TLS allocation or destructor system. No kernel TPIDR is reused.
Call yield periodically during computation. Scheduling remains cooperative;
this is not a general preemptive CLR thread PAL yet.

wait_word atomically compares an aligned app-owned uint32 and registers relative
to wake_word. Mismatch returns PIN_E_AGAIN. Wake returns 0 even if the value is
unchanged, so always recheck predicates. Relative monotonic timeouts use zero for
polling and UINT64_MAX for infinite waits. Timeout returns PIN_E_TIMEDOUT without
ending the thread. Publish predicates with release stores and read with acquire.
Native blocked contexts are skipped until wake/deadline/lifecycle notification;
they no longer poll continuously on an otherwise occupied application core.

pin_thread_sync.h provides zero-initialized, nonrecursive mutexes and condition
variables over these primitives. Only the owner may unlock a mutex. A condition
wait returns holding the mutex, including on timeout; predicate checks belong in
a loop under that mutex. Signal one waiter with count=1 or broadcast UINT32_MAX.
The 32-bit notification sequence saturates rather than wrapping; after saturation
waits conservatively yield spurious notifications. Reinitialize an unused object
to regain sleeping behavior. Never reset or free a live synchronization object.
The helpers use no libc, global errno, or ordinary ABI calls and compile as C/C++.

Home/overlay and watcher pause waits for current-generation acknowledgments.
Blocked contexts wake for pause, resume and cancellation. Quit/force-close waits
for all workers to retire before reclaiming memory. Missing checkpoints after
two seconds or worker faults still trigger emergency reset. Snapshot and dashboard
suspension remain refused for a thread session until teardown. These are current
limits, not assertions of production fault containment or suspend support.

PTH1 minor 3 appends main_call at byte 112 (table size 120). A worker can request
a callback on the owning foreground main context at its next cooperative pump.
The worker waits for its real result; callbacks are serialized and nested
main_call returns PIN_E_BUSY. Main PTH waits/joins and ordinary yields service
requests. Calls remain pending through pause and are discarded on cancellation
before app memory is reclaimed. The callback and argument/result storage must
belong to the application and remain alive until return.

Callbacks use MAIN TLS/errno and ordinary ABI ownership. They must not exit,
suspend, or wait for a worker that depends on the callback. Do not hold locks
main or the callback needs. This explicit dispatch does not make arbitrary ABI
calls safe directly from workers. Initialize integration on main before workers.
The native Mesa transport uses it for serialized GPU services while preserving
main errno and reporting errors to the requesting worker.

An optional strong __pin_platform_init implementation runs after libpin's heap
and logging/exit hooks are initialized, before C/C++ constructors. Platform
libraries can install their thread/runtime integration here. The SDK supplies
an empty weak definition, so ordinary games retain the existing startup path
and static PIEs never acquire an undefined weak dynamic relocation.

Production gates still include broader worker ABI services, compiler/runtime TLS,
worker-side spawn/join, instruction-level preemption/fault isolation, and
snapshot lifecycle support. The original two-context bootstrap passed on the Pi;
new scheduler hardware evidence is recorded in the companion kni-pinstant report.

Kernels advertising PIN_THREAD_MAIN_CALL_DISPLAY (256) allow display_commit
inside a dispatched main_call callback. The commit still waits for the real
scanout latch, but defers lifecycle pumping until the outer main checkpoint.
Callbacks must still return before exit/suspend or joining a worker that needs
main dispatch. Drivers must query this capability before asynchronous display
callbacks; PTH1 minor 5 alone does not imply it. No table offsets or v1 slots
change. Native Vulkan keeps synchronous presentation when the bit is absent.
