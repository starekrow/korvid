// Korvid platform: what an IoQueue keeps for itself. A request while the queue has it, and
// a mount. Neither is in io.h: both hold the OS's handles and the backends' bookkeeping,
// which nothing outside the module has a use for.
#pragma once
#include "korvid/platform/io.h"
#include "korvid/core/path.h"

namespace kv {

struct IoEntry {
    PathBuf    path;          // the file, or "<pack>:<entry>" for a read from a pack; on the entry's allocator past its inline bytes
    Allocator* alloc;
    IoPriority priority;
    IoStatus   status;
    u64        user;
    const void* owner;    // whose list its completion goes on; null: the shared one
    bool       dropped;   // drain's: its completion is freed as it comes, nobody is waiting
    u64        sequence;  // submission order, for stable priority ordering
    bool       write;     // a write: `buf` holds the copy to write, `size` its length
    bool       stat;      // a stat: on the ring, `buf` holds the kernel's answer and a copy of the path
    IoTask*    task;      // a task, or a stat on the task workers: its node, until the pump completes it
    u8         provider;  // a provider's request (io_provider.h): its id; 0 for the queue's own
    // The ring's bookkeeping while a request is in flight.
    Handle     fd;
    u8*        buf;
    usize      size;      // the file's size at open, or the bytes to write
    usize      done;      // bytes read or written so far
    bool       in_flight;
    // A ranged read: `length` bytes at `offset` (from a pack, on the pack's own descriptor,
    // which the entry borrows). Then, for a deflated entry, `unpacked` bytes inflated;
    // `check` compares the CRC-32 of what is delivered with `crc`. `clip`: a read_file
    // range, cut to the file at open, where the end of the file is not an error.
    bool       ranged;
    bool       clip;
    bool       fd_borrowed;
    bool       check;
    u16        method;
    i32        fail_errno; // resolved as missing or unreadable: completes Failed at the pump
    u64        offset;
    usize      length;
    usize      unpacked;
    u32        crc;
    // The process's tree (engine slice 16, KR58): `tree`, a stat answered from it, so never
    // on the ring. `cut`: a range of a deflated entry, `cut_length` bytes at `cut_offset` of
    // what inflates (0 meaning to its end), cut once it is whole.
    bool       tree;
    bool       cut;
    u64        cut_offset;
    usize      cut_length;
};

// Where read_asset looks: a directory, or a pack (a zip) whose table was read at mount.
struct IoMount {
    PathBuf   path;        // the directory (with a trailing '/') or the pack file
    bool      is_pack = false;
    Handle    fd;          // the pack's file, open for the queue's life
    u64       base = 0;    // where the archive starts in that file (a pack inside another archive)
    PathBuf   prefix;      // only the archive's entries under this are seen, without it ("assets/")
    // Where it is in the tree ("/assets", "/assets/skins/blue"): only paths under it are
    // looked for in it, named without it. A held directory's every file is inside `real`,
    // the directory with its links resolved ('/' ended).
    PathBuf   at;
    bool      held = false;
    PathBuf   real;
    PackTable table;
    IoMountCaps caps;      // an archive's: what an entry may claim (engine slice 16, Z1)
    // IoMountWatch: the archive's file as last read, and when the pump next looks at it.
    bool      watch = false;
    i64       watched_mtime = 0;
    u64       watched_size = 0;
    f64       next_check = 0;
    u32       generation = 0;  // times read again after its file changed
    // A directory's listings by name, for a path whose case is not the file's (engine slice
    // 15, P6): made at a directory's first miss, made again when its time changes.
    struct DirNames { PathBuf dir; i64 mtime_ns; bool racy; Array<char> names; }; // racy: listed too soon after the change to trust the time (io.cc, find_folded)
    Array<DirNames>* folds = nullptr;
    void free_paths() {
        path.free(); prefix.free(); at.free(); real.free();
        if (folds) { for (DirNames& d : *folds) { d.dir.free(); d.names.free(); } folds->free(); mem_free(folds); folds = nullptr; }
    }
};

// The process's tree (io_tree_attach): `path` an absolute path under /assets or /user while
// a tree is attached, resolved into `tree`. False for every other path: the OS's.
bool io_tree_of(const char* path, PathBuf& tree);
// What the tree has at `tree`: as io_stat_errno does, 0 with kind None when nothing is there.
i32  io_tree_stat(const char* tree, IoStat* out);
bool io_tree_read(const char* tree, IoBytes* out, Allocator* alloc, i32* err);
bool io_tree_list(const char* tree, u32 flags, bool (*fn)(void* user, const IoDirEntry& e), void* user, i32* err);
i32  io_tree_walk(const char* tree, bool (*fn)(void* user, const char* relative, const IoStat& st), void* user, i32* err);

// Whether an archive's entry claims more than its mount's caps allow: logged the first time
// it is asked for, by `name`, and marked so it is logged once. The reads that would allocate
// for it fail EFBIG instead.
bool io_entry_over_caps(const IoMount& m, PackEntry& e, const char* name);

// A request has finished: its completion onto its owner's list (or freed, for one a drain
// dropped). Every backend ends a request here.
void io_complete(IoQueue& q, IoCompletion c);
// Counts a request just made as its owner's, making the owner's list at its first.
void io_owner_took(IoQueue& q, const void* owner);
// Whether the queue's own requests (reads, writes, stats, tasks) hold every entry they may.
bool io_files_full(const IoQueue& q);

// Providers and streams, as the queue sees them (io_stream.cc).
void io_providers_pump(IoQueue& q);
bool io_providers_cancel(IoQueue& q, Handle h, IoEntry& e);
void io_providers_owner_gone(IoQueue& q, const void* owner);
void io_providers_entry_gone(IoQueue& q, Handle h, const IoEntry& e); // an entry of a provider's about to be destroyed: its completion taken
u32  io_providers_capacity(const IoQueue& q);
void io_providers_free(IoQueue& q);                         // each stopped, then gone
void io_providers_lock_wake(IoQueue& q, bool lock);         // around a change to set_wake's values
bool io_is_stream(const IoQueue& q, Handle h);
// Whether the holder has something to read on a stream: bytes, or the end or a failure it
// has not read yet (an alert's question, alert.cc).
bool io_stream_unread(const IoQueue& q, Handle h);
void io_streams_close(IoQueue& q, const void* owner, bool all); // the owner's streams, or every one
void io_streams_free(IoQueue& q);

} // namespace kv
