// Korvid platform: the I/O queue. Batched async requests with priorities, cancellation
// and completions, the shape of io_uring: submit any time; the pump moves finished work
// onto the completion list once per frame; completions stay there until a consumer reaps
// them, taking ownership of the data. Nothing completes inline.
//
// Two backends behind one shape. The ring: the pump hands reads to the OS's async ring
// and reaps what has finished without waiting (io_uring on Linux, by raw syscalls; I/O
// rings on Windows 11; a few workers behind the same seam on the Apple family and
// Android, which have no ring an app may use). The synchronous one, when the ring cannot
// be set up or a caller asks: the pump performs the reads itself, in priority order, on
// the same OS layer the blocking calls below use. Callers see the same queue either way;
// a test that wants the ordering of the synchronous path asks for it.
//
// The pump is bounded by bytes, not requests: handing a read to the kernel costs time in
// proportion to its size (page cache allocation, and on a hot cache the whole read runs
// inside the submit), so a pump admits reads until bytes_per_pump would be passed, and
// never more than bytes_in_flight at once. The rest wait for the next pump. Requests at
// IoPriority::Idle are never admitted by the pump at all: they wait for pump_idle, which
// the platform module calls from its Work unit with the time the Work cycle has left.
//
// A path has no limit of the queue's: one of 256 bytes or more is copied into a block
// from the request's allocator, and a path the OS refuses (past 4,096 bytes on Linux)
// completes Failed with the OS's error. Mounts are the exception: a mount's path is 255
// bytes at most.
//
// Whose a request is. Many modules share the platform's queue, so a request names its
// owner: any address that is the submitter's own (its state), the same `const void* owner`
// a watch is stated under (module.h). Its completion goes on that owner's list and nobody
// else's: completions(owner) is only what is yours, in the order it finished, and a module
// that shuts down with requests out says drain(owner). A request with no owner (null) goes
// on the one list such requests share: right for a queue with one user (a tool's own, a
// test's) and for a holder that asks for its request by handle (take).
#pragma once
#include "korvid/core/array.h"
#include "korvid/core/atomic.h"
#include "korvid/core/handle.h"
#include "korvid/core/os_error.h"
#include "korvid/core/path.h"
#include "korvid/core/pool.h"
#include "korvid/pack/zip.h"
#include "korvid/platform/os_handle.h"

namespace kv {

struct Engine;
struct IoRing;

enum class IoPriority : u8 { Idle, Low, Normal, High }; // Idle: served only from idle time
enum class IoStatus : u8 { Pending, Done, Failed, Cancelled };
// Ring: the platform's async ring, io_uring on Linux and I/O rings on Windows 11.
enum class IoBackend : u8 { Auto, Sync, Ring };

struct IoBudget {
    usize bytes_per_pump      = 8u << 20;  // admitted per pump; 0: unlimited. At least one read always goes.
    usize bytes_in_flight     = 64u << 20; // outstanding at once; 0: unlimited
    usize idle_bytes_per_call = 4u << 20;  // the most one idle call may admit; idle_bytes_for sizes it to the time
};

struct IoRequest {
    const char* path     = nullptr;             // copied; for read_asset, the logical path
    Allocator*  alloc    = nullptr;             // the completion's bytes come from here; null: general
    IoPriority  priority = IoPriority::Normal;
    u64         user     = 0;                   // handed back untouched
    const void* owner    = nullptr;             // whose list the completion goes on (above); null: the shared one
    // A part of the file, for read_file: `length` bytes from `offset`. 0: to the end of the
    // file, so the defaults are the whole file. The file's end ends a range that runs past
    // it (the completion's size says how many came), and an offset past the end is Done
    // with 0 bytes. The budget counts what the range reads. read_asset ignores both.
    u64         offset   = 0;
    usize       length   = 0;
};

// A file's bytes, with a NUL after them (not counted in size), so text can be used as a
// C string. What a read gives, blocking (io_read_file) or from the queue (a completion's
// `bytes`): the same thing either way, freed the same way. free() returns them to the
// allocator they came from, and leaves the record empty.
struct IoBytes {
    u8*        data  = nullptr;
    usize      size  = 0;
    Allocator* alloc = nullptr;
    usize      cap   = 0; // the block's size when more than size + 1 (an HTTP response's head rides after its body); 0: size + 1
    void free();
};

// What a path names, following links: io_stat_file's answer, and stat_file's in its completion.
// `volume` is the file system it is on, for comparing with another stat's and nothing
// else: equal while one volume is mounted there, different for another volume at the same
// path (a disk unplugged leaves its mount point an empty directory on the parent's).
// st_dev on POSIX, the volume serial number on Windows. 0 where it was not asked:
// io_list_files_stat's walk, and io_list_dir without IoListSizes.
// mtime_ns is nanoseconds from the OS's epoch: for comparing with another, nothing else.
// `kind` is what is there: nothing, a file, a directory, or something else (a device, a
// socket), which is neither is_file() nor is_dir().
enum class IoKind : u8 { None, File, Dir, Other };
struct IoStat {
    IoKind kind     = IoKind::None;
    u64    size     = 0;
    i64    mtime_ns = 0;
    u64    volume   = 0;
    bool is_file() const { return kind == IoKind::File; }
    bool is_dir() const { return kind == IoKind::Dir; }
};

// A whole-file write: the bytes are copied at submission, so the caller's buffer is free
// to go at once. The file is created or truncated. The completion carries no data.
struct IoWriteRequest {
    const char* path     = nullptr;
    const void* data     = nullptr;
    usize       size     = 0;
    Allocator*  alloc    = nullptr;             // the copy lives here until the write is done; null: general
    IoPriority  priority = IoPriority::Normal;
    u64         user     = 0;
    const void* owner    = nullptr;             // as IoRequest's
};

// ---- Tasks ----------------------------------------------------------------------------
// Blocking work that is not one read or one write: a child process run to its end, a file
// hashed or copied as it streams. What a tool waits on, as I/O: submitted any time, run off
// the caller's thread, finished onto the same completion list at the pump, reaped the same
// way. A task runs on the queue's task workers (threads of its own: start_tasks), and is
// taken by a worker the moment one is free and its lane has room, not at the next pump: a
// worker that finishes one takes the next, so a lane stays full however often the queue
// is pumped. Within the lanes with room, higher priority first, then submission order.
//
// A task touches only its `arg`, which is the caller's and stays where it is until the
// completion is reaped (the queue never frees it). It returns 0 (Done) or an error by
// name (Err::NoMemory: Failed, in the completion's `error`). A task cancelled before it starts never
// runs; one cancelled while it runs sees ctl.cancelled() and may stop early. Either way
// it completes as Cancelled.
struct IoTaskCtl {
    u32  flag = 0;
    bool cancelled() const { return atomic_load(&flag, MO_RELAXED) != 0; }
};
typedef i32 (*IoTaskFn)(void* arg, const IoTaskCtl& ctl);
struct IoTaskRequest {
    IoTaskFn    fn       = nullptr;
    void*       arg      = nullptr;
    const char* name     = "";                  // what describes it: the handle's description, logs; copied
    u8          lane     = 0;                   // [0, kIoLanes)
    IoPriority  priority = IoPriority::Normal;  // Idle runs last, but runs: tasks have no idle pump
    u64         user     = 0;
    const void* owner    = nullptr;             // as IoRequest's
};
constexpr u32 kIoLanes = 8;
struct IoTask;  // the workers' node (io_task.cc)
struct IoTasks; // the workers, their lists and the lanes
struct IoEntry; // a request while the queue has it: its path, its state, the backend's bookkeeping (src/io_internal.h)
struct IoMount; // a directory or a pack that read_asset looks in (src/io_internal.h)

// A watched archive's mount, changed (IoQueue::mount_changes): read again from its new file,
// or, `gone`, unmounted because the file is gone or no longer a usable zip.
struct IoMountChange {
    PathBuf at;
    bool    gone = false;
};

// What a mounted archive may claim, checked from its central directory before a byte is
// allocated for it: an archive is often a stranger's (a skin a user dropped in), and a zip's
// sizes are its own word. An entry past `entry_bytes`, or deflated past `ratio` times its
// stored size, is listed with its size but fails to read with EFBIG, logged once by name.
// An archive past `entries`, or whose entries claim more than `total_bytes` inflated, is
// refused at mount with EFBIG. A mount without caps of its own has the defaults (engine
// slice 16, Z1 and KR58).
struct IoMountCaps {
    u64 entry_bytes = 256ull << 20; // one entry, inflated
    u32 ratio       = 1032;         // inflated to stored, for a deflated entry: deflate's own limit, so only a lie is refused
    u32 entries     = 65535;        // entries in the archive
    u64 total_bytes = 1ull << 30;   // every entry's claimed size, summed
};

struct IoCompletion {
    Handle   request;
    IoStatus status  = IoStatus::Pending;
    IoBytes  bytes;            // a read's contents, as io_read_file gives them: the taker's, to bytes.free(). Empty for a write, a stat, a task
    usize    written = 0;      // a write's bytes
    u64      user    = 0;
    i32      error   = 0;      // why it failed: compared by name (Err::Denied, core/os_error.h)
    IoStat   stat;             // a stat_file's answer: all false and zero for a path where nothing is
    const void* owner = nullptr; // the request's
    Handle   made;             // what the request brought into being, if anything: a stream (a connect's, a listener's connection), a listener. Empty for a file's
    // Failed because nothing is there: no such file, or no mount has the asset.
    bool not_found() const { return status == IoStatus::Failed && error == Err::NotFound; }
};

// One owner's finished requests, and how many it still has out.
struct IoOwned {
    const void*         owner = nullptr;
    Array<IoCompletion> done;    // finished, not yet reaped: oldest first
    u32                 out = 0; // submitted, not yet finished
};

// ---- Streams (net slice 2, Q2) ----------------------------------------------------------
// A stream is a handle of the queue's ("platform.stream") over two bounded byte queues: one
// the holder reads, filled by a backend; one the holder writes, drained by it. The holder
// never waits, whatever is at the far end: a socket of the net module's today. Its calls
// are the queue's thread's, and each is a copy and a few atomics: no lock, no system call,
// no allocation. The contract is NetSocket's (net.h), word for word: read says -1 at the
// far end's end, and the stream still takes writes (the answer to a half-close); it is
// over once both ends have said theirs, or on a failure. A backend's side is in
// io_provider.h.
//
// A queue starts at 4 KiB (or its limit, if less) and doubles as it fills, up to its limit
// (net slice 2, Decided 6): an idle stream holds little. The inbound one is grown by its
// backend; the outbound one by the holder's write, from a buffer the backend has put on
// offer, so a write never allocates. room() is what fits now, and a write within it is
// never refused; short of the limit it also asks the backend for the whole limit, so a
// caller that waits for room sees it a moment later. A write past room() is refused and
// asks for what it needed, as one past the limit is refused.
struct IoStreamInfo {
    bool open   = false; // the handle is live and the stream not over
    bool ended  = false; // read has seen the far end's end: no more will come
    bool shut   = false; // shut_write said this end's
    bool closed = false; // over both ways: a failure (`error`), or both ends said theirs
    i32  error  = 0;     // why it failed, by name (Err::Reset); 0 for an end in order
    u64  bytes_in = 0, bytes_out = 0; // read by the holder; taken by the backend
    u32  in_limit = 0, out_limit = 0;
    u32  in_cap = 0, out_cap = 0;         // what each holds now: it starts small and grows to its limit as it fills
    u32  in_queued = 0, out_queued = 0;   // waiting to be read; written and not yet taken
    u32  in_high = 0, out_high = 0;       // the most either queue has held
    u64  refused = 0;                     // writes refused for want of room
};
// A splice (net slice 2, N19): everything `from` receives is written to `to` by their
// backend, until `from` ends; then `to` is shut (with `shut_after`) and the request
// completes with the count in `written`. While it runs, `from`'s read and `to`'s write are
// the backend's: the holder's read says 0 and its write false. The pace is `to`'s.
// splice(c, c) is an echo. Both must be one backend's, one that splices.
struct IoSpliceRequest {
    Handle      from, to;
    bool        shut_after = true;
    IoPriority  priority = IoPriority::Normal;
    u64         user = 0;
    const void* owner = nullptr;
};
struct IoStreamSlot;  // the holder's record of a stream (src/io_stream.cc)
struct IoProviders;   // the providers added (io_provider.h)

struct IoQueue {
    Pool<IoEntry>*      entries = nullptr; // the requests the queue has, by handle: the queue's own, made by init
    IoTasks*            tasks = nullptr; // start_tasks's workers; none until then
    void              (*wake_fn)(void* user) = nullptr; // set_wake's
    void*               wake_user = nullptr;
    u32                 tasks_pending = 0, tasks_done = 0, tasks_failed = 0;
    Array<IoMount>*     mounts = nullptr; // searched last first: the queue's own (mount_count, mount_table)
    Array<Handle>       retired_fds; // unmounted packs' files, closed once no read queued or in flight borrows them
    Array<IoMountChange> changes;    // what the last pump found of watched mounts (IoMountWatch): read with mount_changes()
    Array<Handle>       queued;    // submitted, not yet performed or handed to the ring
    Array<IoCompletion> completed; // finished, not yet reaped: the requests with no owner
    Array<IoOwned>*     owned = nullptr; // each owner's list, made at its first request
    u32                 unreaped = 0; // completions on every list
    IoRing*             ring = nullptr; // the io_uring backend when in use
    IoBudget            budget;
    u64                 next_sequence = 0;
    u16                 kind = 0;
    u32                 reads_done = 0, reads_failed = 0, in_flight = 0;
    u32                 writes_done = 0, writes_failed = 0;
    u32                 stats_done = 0, stats_failed = 0;
    bool                stat_on_tasks = false; // stats go to the task workers even on a ring with its own (a test of that path)
    u32                 pack_reads = 0, inflated = 0, header_reads = 0, crc_failures = 0;
    usize               bytes_in_flight = 0;
    u64                 pumps = 0, pumps_capped = 0; // pumps that left admissible reads waiting on the budget
    u64                 bytes_submitted = 0, idle_calls = 0, idle_bytes = 0;
    f64                 idle_seconds_per_byte = 0.0; // measured over pump_idle calls, smoothed; 0 until the first
    // Providers (io_provider.h): their requests out, the entries they hold, and the most
    // entries the queue's own requests (reads, writes, stats, tasks) may hold.
    IoProviders*        providers = nullptr;
    u32                 providers_pending = 0, provider_live = 0, max_files = 0;
    Pool<IoStreamSlot>* streams = nullptr; // the holders' streams, made at the first
    u16                 stream_kind = 0;

    bool init(Allocator* storage, u32 max_in_flight, IoBackend backend = IoBackend::Auto);
    void free();
    const char* backend_name() const; // "io_uring", "ioring" (Windows), "dispatch" (Apple), "threads" (Android) or "sync"
    // What a waiting loop is woken by when a read on the ring finishes: the ring's own
    // descriptor (OsKind::Ring), readable while completions wait to be taken. The null
    // handle under the sync backend and on every ring but io_uring. PlatformWatch::add(IoQueue&)
    // adds it while reads are in flight.
    Handle wake_handle() const;

    // Submits a read of a file, or of the part of it that `offset` and `length` say. Null
    // handle with a log line if there is no path, no memory for a long one, or the queue
    // is full.
    Handle read_file(const IoRequest& req);
    // Submits a stat of `path`: what io_stat_file says, in the completion's `stat`, with no data.
    // A path where nothing is completes Done with is_file and is_dir false; Failed is an
    // error (no permission on a directory on the way). The queue's thread never waits on
    // the OS: on io_uring it is one IORING_OP_STATX; on a ring without a stat (Windows,
    // Apple, Android) it runs on the task workers. Under the synchronous backend, or with
    // no task workers started, it is done at the pump, as reads are. Priorities order it
    // with reads; the budget does not count it. offset, length and alloc are not used.
    Handle stat_file(const IoRequest& req);
    // Submits a read of a file of the tree by its path (docs/design/paths.md): "/assets/rocks/rock.png",
    // or "rocks/rock.png", which is read from /assets, as C++ writes it. Resolved as
    // io_tree_path says, then looked up in the mounts, the last mounted first: a mount at
    // `at` has the paths under it, named without it. A pack hit is a ranged read of the
    // pack's file (and an inflate, for a deflated entry); a directory hit is a whole-file
    // read. The completion is the same either way; a path no mount has completes Failed with
    // ENOENT, one that does not resolve (above the root, not UTF-8) with EINVAL.
    Handle read_asset(const IoRequest& req);
    // Mounts. `mount` puts a directory, or a pack (a file: read as a zip), at `at`: an
    // absolute path under /assets or /user ("/assets" itself, "/assets/skins/blue",
    // "/user/data"), resolved as a path is; a relative `at` is under /assets. The newest mount
    // at a path wins. A directory is checked to exist; a pack's tail, central directory and
    // index are read now, synchronously, and its descriptor stays open until free(). False
    // with a log line if the directory or the archive is not usable, or `at` is not under
    // /assets or /user, and *err (if given): ENOTDIR, EINVAL, the OS's errno for a file that
    // cannot be opened or read, EILSEQ for one that is not a usable zip.
    //   IoMountHeld: a directory is held inside itself, for what a program is handed rather
    //   than made (a skin a user dropped in): a path whose file, its links resolved, is not
    //   inside it is refused, EACCES, with its name in the log. A path's ".." cannot leave
    //   the mount's `at` either (path_resolve refuses above the root; a mount's own reads
    //   see nothing outside `at`).
    // `unmount` takes the newest mount at `at` away: false when there is none. Reads already
    // made complete as they were. mount_dir, mount_pack and mount_pack_at are mounts at /assets.
    //   IoMountWatch: an archive's file is looked at again by the pump, every quarter second.
    //   Replaced, the mount reads its new central directory under the tree's lock, reads made
    //   before complete as they were, and one IoMountChange says so; gone, or no longer a
    //   usable zip, it is unmounted with a log line and an IoMountChange with `gone`. A
    //   directory mount ignores the flag: watch its directory with an FsWatcher.
    enum MountFlags : u32 { IoMountHeld = 1, IoMountWatch = 2 };
    bool   mount(const char* dir_or_pack, const char* at, u32 flags = 0, i32* err = nullptr);
    // The same, an archive held to `caps` rather than the defaults.
    bool   mount(const char* dir_or_pack, const char* at, u32 flags, const IoMountCaps& caps, i32* err = nullptr);
    bool   unmount(const char* at);
    // What the last pump found of the watched mounts (IoMountWatch), until the next pump.
    Span<const IoMountChange> mount_changes() const { return changes.span(); }
    bool   mount_dir(const char* dir, i32* err = nullptr);
    // With a prefix, only the entries under it are mounted, named without it: the part of
    // a larger archive that is this program's (an Android package's "assets/").
    // mount_pack_at mounts an archive that is `size` bytes at `offset` inside a file: a pack
    // stored, uncompressed, as an entry of another archive, read in place with the same
    // ranged reads. io_archive_entry finds such an entry.
    bool   mount_pack(const char* path, const char* prefix = nullptr, i32* err = nullptr);
    bool   mount_pack_at(const char* path, u64 offset, u64 size, const char* prefix = nullptr, i32* err = nullptr);
    // How many mounts there are, in the order they were made (the last is searched first),
    // and a pack mount's table of entries: null for a directory, or past the count.
    // The most requests the queue holds at once: init's max_in_flight, and each provider's
    // own (io_provider.h).
    u32    capacity() const;
    u32    mount_count() const;
    const PackTable* mount_table(u32 mount) const;
    // The tree as a person looks at it (the CLI's /assets and /user, engine slice 15, P12),
    // blocking as io_read_file is: not for a tick's work. A person's request is answered in
    // the frame it is made, so these do not warn as a blocking call in a tick does. `locate` names the mount that has a
    // tree path as a file, found as read_asset finds it (the newest first, whatever its case):
    // its index, or -1 with *err (EINVAL, ENOENT, EACCES for a held mount's link out), and the
    // file's size. `read_now` reads that file whole, NUL-ended past its size. `list_now` calls
    // `fn` for each name in one mount's directory `dir` (a tree path; nothing when `dir` is not
    // under the mount's place), a directory's name '/' ended; a pack's directories come once
    // for each entry under them. `mount_place_of` and `mount_source` say where a mount is in
    // the tree and what it is (the directory, '/' ended, or the pack's file); null past the count.
    i32    locate(const char* path, u64* size = nullptr, i32* err = nullptr);
    bool   read_now(const char* path, IoBytes* out, Allocator* alloc = nullptr, i32* err = nullptr);
    void   list_now(u32 mount, const char* dir, void (*fn)(void* user, const char* name, u64 size), void* user);
    const char* mount_place_of(u32 mount) const;
    const char* mount_source(u32 mount) const;
    // Submits a whole-file write (create or truncate); the bytes are copied now. Same
    // pump, priorities, budget and completions as a read. Null handle as above.
    Handle write_file(const IoWriteRequest& req);
    // Starts `workers` task workers (once: false if they are already there, or a thread
    // will not start). Every lane is unlimited until set_lane says otherwise, so the
    // workers are the only cap.
    bool   start_tasks(u32 workers);
    // At most `limit` of the lane's tasks at once; 0: no limit but the workers. Any time:
    // a raised limit is taken up by the next worker free.
    void   set_lane(u32 lane, u32 limit);
    // For a loop that waits: fn(user) is called, on a worker's thread, each time a task (or
    // a stat on the workers) finishes, so the pump that collects it need not be polled for.
    // Null clears it. A read queued or on the ring calls nothing: it is collected by the
    // next pump, whenever that is. PlatformWatch::add(queue) sets this to wake its engine.
    void   set_wake(void (*fn)(void* user), void* user);
    // Submits a task. Null handle without workers, with a bad lane, or a full queue.
    Handle run_task(const IoTaskRequest& req);
    // Cancels a request that has not completed yet; it completes as Cancelled.
    bool   cancel(Handle request);
    // Once per frame: hand queued reads to the backend within the budget and collect what
    // has finished.
    void   pump();
    // From spare time (the Work cycle): admits up to `bytes` more, idle-priority reads included, and collects
    // what has finished. Returns the bytes admitted; 0 means nothing could go now.
    usize  pump_idle(usize bytes);
    // How many bytes an idle call may admit in `seconds`, from what earlier calls cost:
    // never more than idle_bytes_per_call, never less than a few pages.
    usize  idle_bytes_for(f64 seconds) const;
    // The request's completion, if it has one, off the list and into *out: the read's bytes
    // are the caller's from now on (out->bytes.free()). False while the request is still
    // on its way (is_pending) and for a handle that is not a request's, or was taken
    // already. The non-blocking twin of the blocking call:
    //     IoBytes b; if (io_read_file(path, &b)) { use(b); b.free(); }             // now
    //     Handle h = io->read_file(req);                                           // later:
    //     IoCompletion c; if (io->take(h, &c)) { if (c.status == IoStatus::Done) use(c.bytes); c.bytes.free(); }
    // With no `out`, the completion is dropped and its bytes freed.
    bool   take(Handle request, IoCompletion* out);
    // Whether the request is still queued or in flight: no completion yet, and one to come.
    bool   is_pending(Handle request) const;
    // The owner's unreaped completions, oldest first, and nobody else's: for a consumer of
    // many requests, which reaps each (reap, or take). With no owner, the list the requests
    // with none share. One request's holder asks take().
    //     for (u32 i = 0; i < io->completions(&s).len;) {
    //         IoCompletion c = io->completions(&s)[i];
    //         if (not ready for it) { ++i; continue; }   // stays for a later pass
    //         io->reap(c.request);  use(c);  c.bytes.free();
    //     }
    Span<const IoCompletion> completions(const void* owner = nullptr) const;
    // Completions nobody has reaped yet, on every list: what a loop asks to know whether a
    // tick has something to collect.
    u32    completed_count() const { return unreaped; }
    // The owner's requests that have not finished: queued, in flight or on the workers.
    u32    pending(const void* owner) const;
    // For an owner that is going away (a module's shutdown): its unreaped completions are
    // freed, what it has queued is cancelled, and the queue is pumped until nothing of its
    // is out, so no read lands in an allocator that is gone and no task is left running on
    // an `arg` about to be freed. A task under way runs to its end (it sees ctl.cancelled()).
    // It waits as long as that takes. Nothing of the owner's is left to reap after it.
    void   drain(const void* owner);
    // Takes a completion off the list; its bytes (a copy of the completion holds them) are
    // the caller's to free from now on. Returns false if it was not there (already reaped).
    bool   reap(Handle request);
    // Requests not yet completed: queued, in flight, on the task workers, or a provider's.
    u32    pending() const { return queued.len + in_flight + tasks_pending + providers_pending; }

    // ---- A stream's holder (above). A handle that is not a live stream reads -1, takes no
    // write, has no room and nothing unsent.
    // Bytes copied into buf; 0 when nothing has arrived yet; -1 when no more will come: the
    // far end's end once all before it is read (`ended`), or a failure (`error`).
    i32    read(Handle stream, void* buf, u32 cap);
    // All of `data` queued, or none of it: false when it will not fit (counted, `refused`:
    // room() says what will), after shut_write, or once the stream is over.
    bool   write(Handle stream, const void* data, u32 size);
    u32    room(Handle stream) const;
    u32    unsent(Handle stream) const;
    // This end's end, after what is queued: reads go on until the far end's.
    void   shut_write(Handle stream);
    // The handle is stale at once. What is queued is the backend's to send (for at most 5
    // seconds, net's); nothing more is read.
    void   close(Handle stream);
    bool   stream_info(Handle stream, IoStreamInfo* out) const;
    // A splice's request; null with a log line when either is not a live stream, they are
    // not one backend's or it does not splice, or either is in a splice already or lent
    // (io_stream_lend, io_provider.h).
    Handle splice(const IoSpliceRequest& req);
};

// ---- The process's tree ---------------------------------------------------------------
// One queue's mounts are the process's tree (engine slice 16, KR58): the paths under /assets
// and /user that the regular functions below read through it, on any thread, as they read
// the OS's. io_read_file, io_stat_file, io_list_dir, io_list_files_stat (and io_list_files,
// io_is_file, io_is_dir), and the queue's read_file and stat_file, given an absolute path under
// /assets or /user, read the tree: a directory mount's files as the OS has them, a zip's
// entries as files and their names' directories as directories (each listed once, whatever
// its case, as written). io_write_file, IoFileWriter::open, io_make_dirs, io_remove,
// io_remove_tree, io_rename and the queue's write_file fail EROFS under them: the tree is read
// whole, never written. Every other path is the OS's, as before; with no tree attached, every
// path is, so a tool without an engine sees its own directories named /assets and /user.
//
// The platform module attaches its queue; a test or a tool attaches its own. A mount, an
// unmount and every lookup take the tree's lock, so a worker's read never sees a mount half
// made or one gone; an archive read through a regular function is opened again by its path,
// so an unmount does not close it under the read.
void io_tree_attach(IoQueue& q);
void io_tree_detach(IoQueue& q); // only if it is the one attached; IoQueue::free does it too
bool io_tree_attached(const IoQueue& q);

// ---- Errors ---------------------------------------------------------------------------
// One convention for every blocking call in this header that can fail: its last parameter
// is `i32* err = nullptr`. A failure sets *err (if given) to an errno value, the same on
// every OS (Windows' errors are translated), which os_error_text (core/os_error.h) describes and
// IoCompletion::error carries for the queue's requests; success leaves it alone. The
// return value alone says whether it failed.

// The files under a directory, recursively, in name order per directory, as paths relative
// to it ("maps/town.tmj"). Hidden entries (a leading '.') are skipped. Synchronous: for
// tools and startup, never for a tick. Returns the count, or -1 (*err) if `dir` cannot be
// read; `fn` returning false stops the walk.
i32  io_list_files(const char* dir, bool (*fn)(void* user, const char* relative), void* user, i32* err = nullptr);
// The same walk with each file's size and modification time, as io_stat_file would give them,
// from the listing itself: for a walk that would stat every file, at no cost a file more.
i32  io_list_files_stat(const char* dir, bool (*fn)(void* user, const char* relative, const IoStat& st), void* user, i32* err = nullptr);
// One directory's own entries, not its descendants, for a walk that chooses its own order
// (breadth first, or the directory someone opened before the rest). Blocking and safe on
// any thread: from a job or a queue task (run_task), never from a tick. Entries come in
// name order, bytewise; `fn` returning false stops the listing, which is not a failure.
// False with *err (if given) set when the directory cannot be listed: ENOENT, ENOTDIR,
// EACCES, EIO or the OS's own errno.
//
// Without IoListSizes an entry's kind is the listing's own (d_type on POSIX), and only a
// link, or an entry whose file system does not type it, is asked of: ten thousand files
// list without ten thousand stats. With it, POSIX asks each entry for its size and time
// (readdir has neither); Windows' listing has them either way.
//
// A name is handed back as the OS gave it and opens the same file when joined to `dir`
// and passed to read_file: bytes on POSIX, which need not be UTF-8, and on Windows WTF-8,
// UTF-8 that can also carry the half surrogate pair a UTF-16 name may hold. `utf8` says
// whether it is valid UTF-8, for whoever shows it. Apple's file systems refuse a name that
// is not, so there it is always true.
enum IoListFlags : u32 {
    IoListHidden = 1u << 0, // hidden entries too (a leading '.'; on Windows, the attribute as well)
    IoListSizes  = 1u << 1, // each entry's size and modification time in st
};
struct IoDirEntry {
    const char* name    = nullptr; // the entry's own name, valid during the call
    IoStat      st;                // what it is, following a link; size, time and volume with IoListSizes, else 0
    bool        is_link = false;   // a symbolic link (or a junction): st is its target's, all false if there is none
    bool        hidden  = false;   // one IoListHidden lets through
    bool        utf8    = true;    // false: the name is not valid UTF-8
};
bool io_list_dir(const char* dir, u32 flags, bool (*fn)(void* user, const IoDirEntry& e), void* user, i32* err = nullptr);
// Creates a directory and its parents (mkdir -p). Synchronous; true if it exists after.
// The path may be as long as the OS allows, as io_remove_tree's (on Apple, 1,024 bytes).
bool io_make_dirs(const char* path, i32* err = nullptr);
// Removes a file, or a directory that is empty. Synchronous; true if it is gone after.
bool io_remove(const char* path, i32* err = nullptr);
// Removes a directory and everything under it, hidden entries included; a link inside is
// removed itself, never followed. Synchronous: for tools and tests cleaning up after
// themselves (io_make_temp_dir's directories). True if `path` is gone after; *err is the
// first thing that would not go.
bool io_remove_tree(const char* path, i32* err = nullptr);
// Makes a new, empty directory under the OS's temporary directory, its name starting with
// `prefix`, for a tool's or a test's scratch work; its path (no trailing '/') in out.
// Synchronous. False if none could be made.
bool io_make_temp_dir(const char* prefix, PathBuf& out, i32* err = nullptr);
// The OS's temporary directory itself, for what several runs or several programs must find
// by one name (a lock, a socket's port file): its path, no trailing '/', in out.  or
// /tmp on POSIX; the user's own temporary directory on Windows. What is put there may be
// cleared at any time by the OS: what should last belongs in platform_user_dir's Cache.
bool io_temp_dir(PathBuf& out, i32* err = nullptr);

// ---- Blocking file I/O ----------------------------------------------------------------
// For tools, startup, shutdown and tests: never for a tick, which goes through the queue.
// A dev or debug build holds a paced loop to that: once it has said it is one, a blocking
// call made from one of its systems (these, the listings above, and the waits of net.h and
// process.h) logs a warning naming the call and the system, once for each pair. A tool's
// loop is not paced, and its systems may block.
// The same OS layer as the queue's (UTF-8 paths, CreateFileW on Windows), so a file reads
// and writes alike either way. Errors are errno values, as IoCompletion::error (Errors, above).

// Reads a whole file now, its bytes from `alloc` (null: general). False, with `out` empty
// and *err set if given, when it cannot be opened or read.
bool io_read_file(const char* path, IoBytes* out, Allocator* alloc = nullptr, i32* err = nullptr);
// Writes a whole file now: created, or truncated if it exists. False (*err) on failure.
bool io_write_file(const char* path, const void* data, usize size, i32* err = nullptr);
// A file front to back in pieces of up to `chunk` bytes, each handed to fn, which may stop
// the read by returning false. For what does not need the file whole in memory: a hash, a
// copy. False with *err set if it cannot be opened or read (a stop is not a failure).
bool io_read_each(const char* path, bool (*fn)(void* user, const u8* data, usize n), void* user, usize chunk = 1u << 20, i32* err = nullptr);
// Copies a file in pieces, `to` created or truncated; with `hash`, the SHA-256 of what was
// read. False with *err set if either side fails. What was written of `to` stays: a tool
// that must never be seen half done copies to a temporary name and renames it.
bool io_copy_file(const char* from, const char* to, u8 hash[32] = nullptr, i32* err = nullptr);

// A file written in pieces, now: open (created or truncated), write and print as often as
// need be, close. A failure sticks: what follows does nothing, and close reports it.
struct IoFileWriter {
    Handle file;
    i32    error = 0;
    bool open(const char* path);
    bool open_append(const char* path);               // a file that is there, written at its end: nothing truncated or made
    bool write(const void* data, usize size);
    bool print(const char* fmt, ...) KV_PRINTF(2, 3); // formatted, up to 4 KiB a call
    bool sync();                                       // what was written, on the disk (fsync; F_FULLFSYNC on Apple)
    bool close();                                      // false if anything failed
};
// A file read in pieces at any offset, now: for a reader that goes back to the start (a
// request's body sent again) or reads past where the size said (a file that grew). A
// failure sticks, as the writer's.
struct IoFileReader {
    Handle file;
    i32    error = 0;
    u64    size  = 0;  // at open
    bool open(const char* path);
    i64  read_at(void* buf, usize n, u64 at); // the count, 0 at the end, -1 failed (error)
    void close();
};
// That a rename into `dir` is on the disk: the directory's own entry flushed (POSIX;
// nothing on Windows, whose rename writes through). After io_rename, for a file that must
// be there after a power cut.
void io_sync_dir(const char* dir);

// A file that ships with the program, by its name under the program's own directory
// ("shaders/sprite.spv"): beside the executable on the desktop, in an Apple bundle's
// resources, inside the package on Android (a stored or deflated entry under "assets/").
// What must be read before the mounts exist, or by something that has no queue. Blocking,
// as io_read_file, which it is everywhere but Android. False with *err set if given; from a
// package, ENOENT for no such entry and, each logged with the entry's name, EIO for an
// archive that ends inside it and EILSEQ for data that does not inflate or fails its CRC-32.
bool io_read_bundled(const char* name, IoBytes* out, Allocator* alloc = nullptr, i32* err = nullptr);
// A path of the tree as read_asset and the asset module read it (engine slice 15, P5):
// path_resolve from /assets, so "rocks/rock.png", "./rocks//rock.png", "rocks\rock.png" and
// "/assets/rocks/rock.png" are one path. 0, or EINVAL (above the
// root, not UTF-8, empty) with `out` empty.
i32  io_tree_path(const char* text, PathBuf& out);
// Where a stored (uncompressed) entry's bytes are inside a zip archive, for mount_pack_at.
// False if the archive cannot be read (*err: the OS's errno, or EILSEQ for what is not a
// zip), has no such entry (ENOENT), or holds it deflated (EINVAL).
bool io_archive_entry(const char* archive, const char* name, u64* offset, u64* size, i32* err = nullptr);

// Renames a file, replacing one already at `to`: on one file system, all at once, so a
// reader sees the old file or the new and never half of either. How a file is written
// whole: to a temporary name beside it, then renamed.
bool io_rename(const char* from, const char* to, i32* err = nullptr);
// What a path names, with its size and modification time, now, on the calling thread: for
// tools. A tick asks IoQueue::stat_file. False if nothing is there (*err: ENOENT or
// ENOTDIR) or it cannot be asked (any other errno).
bool io_stat_file(const char* path, IoStat* out, i32* err = nullptr);
// Whether the file system under `path` may change without this machine hearing of it:
// a network share (NFS, SMB; on Windows a mapped or \\server path; on Apple a volume
// not local), or on Linux any FUSE mount (sshfs, rclone). An OS's change notifications
// report only this machine's writes there, so FsWatcher polls such a root (fs_watch.h).
// Blocking: one statfs, or on Windows two calls about the volume. False if the path
// cannot be asked.
bool io_path_is_remote(const char* path);
// The process's working directory, '/' separated, no trailing slash.
bool io_current_dir(PathBuf& out, i32* err = nullptr);
bool io_is_file(const char* path);
bool io_is_dir(const char* path);

// A lock between processes, by a file's name: for a program that must be the only one
// working on something (a tool on its output tree). Asked for without waiting. True with
// *lock: this process has it, and `who` and its process id are the file's one line
// ("watch 1234"), for whoever finds it taken. It is held until io_unlock_file, or until
// the process ends, however it ends: the OS lets go of it, so no lock is ever stale.
// False with *err EWOULDBLOCK: another process has it, and `holder` (if given) is its
// line. False with any other *err: the file cannot be made. flock on POSIX; LockFileEx on
// Windows, on a byte past the end so the line stays readable.
bool io_lock_file(const char* path, const char* who, Handle* lock, char* holder = nullptr, u32 holder_cap = 0, i32* err = nullptr);
void io_unlock_file(Handle lock);

// Says the loop now running is paced (the frame loop does, for as long as it runs): the
// blocking calls warn when a system makes them (above). Off by default, and in a ship build
// it does nothing.
void io_warn_blocking_in_ticks(bool on);
// How many such warnings there have been: for a test, and a run's last line. 0 in a ship build.
u32  io_blocking_warnings();
// A thread that must never block (the net module's, which every connection waits on): a
// blocking call made on it warns in a dev or debug build, paced loop or not, once for each
// call, naming the thread by `name` (static text; null: no longer). The thread's own
// wait says it is meant: io_blocking_meant(true) before it, (false) after.
void io_warn_blocking_on_thread(const char* name);
void io_blocking_meant(bool on);

// The platform module's queue, or null if the module is not started.
IoQueue* platform_io(Engine& e);

} // namespace kv
