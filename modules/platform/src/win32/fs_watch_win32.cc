// The watcher on Windows: ReadDirectoryChangesW. One handle per root watches the whole tree
// under it (bWatchSubtree), overlapped, so a poll only asks whether the read has finished
// and never waits; a finished read is taken apart and the next one started at once, so
// what happens between polls queues in the OS's buffer, as inotify's does.
// With a wake (FsWatcher::set_wake), each pending read has a one-shot wait in the thread
// pool on its event, which calls the wake as the read finishes (KR26).
//
// Windows says what changed by name but not whether the name was a directory, and once a
// thing is gone it cannot be asked. So each root keeps the directories it knows of: a name
// that was one is reported DirRemoved, a directory's own "modified" (its listing changed)
// is not reported at all, and a directory that appears is walked for what it already holds
// (the contract: DirAdded, then Added for every file in it). The OS's buffer overflowing
// (a read that finishes with nothing in it) is Rescan, as inotify's IN_Q_OVERFLOW is.
#include "../fs_watch_internal.h"
#include "../os_file.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/map.h"
#include "korvid/platform/module.h"
#include "wide.h"
#include <string.h>

namespace kv {

namespace {

constexpr DWORD kBufBytes = 64 * 1024; // what one read can hold; the OS's limit for a network share
constexpr DWORD kFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE |
                          FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION;

char* win_dup_str(const char* s) { // null when the heap refuses
    usize n = strlen(s) + 1;
    char* p = (char*)mem_alloc(n);
    if (!p) return nullptr;
    memcpy(p, s, n);
    return p;
}

} // namespace

struct FsWinRoot {
    u32         id = 0;
    char*       dir = nullptr;       // as given, without a trailing '/'
    HANDLE      handle = INVALID_HANDLE_VALUE;
    OVERLAPPED  ov{};
    void*       buf = nullptr;       // kBufBytes, DWORD aligned, owned by the pending read
    bool        pending = false;
    bool        gone = false;        // the root itself went: reported, nothing more to read
    Array<char*> dirs;               // directories under the root, relative, '/' separated
    Map<u64, u32> dir_at;            // a directory's path hash -> its index in dirs: a big tree's
                                     // thousands of directories are not each compared with all
    // set_wake's (KR26): a one-shot wait on ov.hEvent, the thread pool's, that calls the
    // wake when the pending read finishes. Spent once it fires (`fired`), and registered
    // again by the poll that takes the read, so a root nobody polls wakes nobody twice.
    struct FsNative* owner = nullptr;
    HANDLE      wait = nullptr;
    u32         fired = 0;           // atomic: the wait called the wake
};

struct FsNative {
    Array<FsWinRoot*> roots;
    void (*wake)(void* user) = nullptr; // written only while no root has a wait
    void* wake_user = nullptr;
};

namespace {

bool is_known_dir(const FsWinRoot& r, const char* rel) {
    const u32* at = r.dir_at.find(hash_str(rel));
    if (!at) return false;
    if (strcmp(r.dirs.data[*at], rel) == 0) return true;
    for (char* d : r.dirs) if (strcmp(d, rel) == 0) return true; // two paths, one hash: look the long way
    return false;
}

void add_dir(FsWinRoot& r, const char* rel) {
    if (is_known_dir(r, rel)) return;
    char* copy = win_dup_str(rel);
    if (!copy) { KV_WARN("platform", "fs_watch: no memory to know the directory '%s'", rel); return; }
    u64 h = hash_str(rel);
    if (!r.dir_at.has(h)) r.dir_at.set(h, r.dirs.len);
    r.dirs.push(copy);
}

void index_dirs(FsWinRoot& r) {
    r.dir_at.clear();
    for (u32 i = 0; i < r.dirs.len; ++i) { u64 h = hash_str(r.dirs.data[i]); if (!r.dir_at.has(h)) r.dir_at.set(h, i); }
}

// Forgets rel and every directory under it. Rare (a directory went), so the index is
// simply made again after.
void drop_dirs(FsWinRoot& r, const char* rel) {
    usize n = strlen(rel);
    bool dropped = false;
    for (u32 i = r.dirs.len; i-- > 0;) {
        char* d = r.dirs.data[i];
        if (strncmp(d, rel, n) != 0 || (d[n] != 0 && d[n] != '/')) continue;
        mem_free(d);
        r.dirs.data[i] = r.dirs.data[r.dirs.len - 1];
        --r.dirs.len;
        dropped = true;
    }
    if (dropped) index_dirs(r);
}

void forget_dirs(FsWinRoot& r) {
    for (char* d : r.dirs) mem_free(d);
    r.dirs.len = 0;
    r.dir_at.clear();
}

struct WalkInto { FsWinRoot* root; const char* prefix; FsSink* sink; };

// What fs_walk finds under a directory that appeared: remembered, and said when there is
// a sink.
void walk_entry(void* user, const FsWalkEntry& e) {
    WalkInto* w = (WalkInto*)user;
    LocalPath rel;
    if (w->prefix[0]) rel.setf("%s/%s", w->prefix, e.path);
    else rel.set(e.path);
    if (e.is_dir) {
        add_dir(*w->root, rel.c_str());
        if (w->sink) w->sink->emit(FsEventKind::DirAdded, w->root->id, rel.c_str(), nullptr);
    } else if (w->sink) {
        w->sink->emit(FsEventKind::Added, w->root->id, rel.c_str(), nullptr);
    }
}

// Walks root/rel ("" for the root) and remembers its directories; with a sink, says what is there.
void walk_under(FsWinRoot& r, const char* rel, FsSink* sink) {
    LocalPath abs;
    if (rel[0]) abs.setf("%s/%s", r.dir, rel);
    else abs.set(r.dir);
    WalkInto w{&r, rel, sink};
    fs_walk(abs.c_str(), walk_entry, &w);
}

// Starts the next read. False if the OS will not (the root went, or the handle is bad).
bool arm(FsWinRoot& r) {
    r.pending = false;
    ResetEvent(r.ov.hEvent);
    if (!ReadDirectoryChangesW(r.handle, r.buf, kBufBytes, TRUE, kFilter, nullptr, &r.ov, nullptr)) return false;
    r.pending = true;
    return true;
}

// The pool's thread: the read finished (its event is set). Once, till registered again.
VOID CALLBACK root_ready(PVOID ctx, BOOLEAN) {
    FsWinRoot& r = *(FsWinRoot*)ctx;
    atomic_store(&r.fired, 1u, MO_RELEASE);
    r.owner->wake(r.owner->wake_user);
}

// Registers the root's wait when there is a wake and a read to wait for. An event already
// set (the read finished before this) fires it at once, so nothing between is missed.
void watch(FsWinRoot& r) {
    if (!r.owner->wake || !r.pending || r.gone || r.wait) return;
    atomic_store(&r.fired, 0u, MO_RELEASE);
    if (!RegisterWaitForSingleObject(&r.wait, r.ov.hEvent, root_ready, &r, INFINITE, WT_EXECUTEONLYONCE)) {
        r.wait = nullptr;
        KV_WARN("platform", "fs_watch: no wait on '%s' (error %lu): it is heard at the next poll", r.dir, (unsigned long)GetLastError());
    }
}

// Unregisters it, waiting out a call under way: after this nothing of the root's runs on
// the pool's thread.
void unwatch(FsWinRoot& r) {
    if (!r.wait) return;
    UnregisterWaitEx(r.wait, INVALID_HANDLE_VALUE);
    r.wait = nullptr;
}

void close_root(FsWinRoot* r) {
    unwatch(*r); // before the event and the root go
    if (r->handle != INVALID_HANDLE_VALUE) {
        if (r->pending) {
            CancelIoEx(r->handle, &r->ov);
            DWORD n = 0;
            GetOverlappedResult(r->handle, &r->ov, &n, TRUE); // the OS lets go of the buffer
        }
        CloseHandle(r->handle);
    }
    if (r->ov.hEvent) CloseHandle(r->ov.hEvent);
    forget_dirs(*r);
    r->dirs.free();
    r->dir_at.free();
    if (r->buf) mem_free(r->buf);
    if (r->dir) mem_free(r->dir);
    mem_free(r);
}

bool root_still_there(const FsWinRoot& r) { return os_path_kind(r.dir) == OsPathKind::Dir; }

// The records of one finished read, in the order the OS wrote them.
void take(FsWinRoot& r, DWORD bytes, FsSink& sink) {
    const u8* p = (const u8*)r.buf;
    const u8* end = p + bytes;
    for (;;) {
        const FILE_NOTIFY_INFORMATION* fi = (const FILE_NOTIFY_INFORMATION*)p;
        if ((const u8*)fi + sizeof(FILE_NOTIFY_INFORMATION) > end) return;
        // The name is not NUL-ended in the record: copied out, of any length, and ended.
        u32 wn = fi->FileNameLength / sizeof(wchar_t);
        LocalPath relbuf;
        bool named = false;
        if (wn > 0) {
            wchar_t* wname = (wchar_t*)mem_alloc(((usize)wn + 1) * sizeof(wchar_t));
            if (wname) {
                memcpy(wname, fi->FileName, wn * sizeof(wchar_t));
                wname[wn] = 0;
                named = narrow(wname, relbuf, true);
                mem_free(wname);
            }
        }
        const char* rel = relbuf.c_str();
        if (named) {
            switch (fi->Action) {
            case FILE_ACTION_ADDED:
            case FILE_ACTION_RENAMED_NEW_NAME: {
                LocalPath abs;
                abs.setf("%s/%s", r.dir, rel);
                if (os_path_is_dir_link(abs.c_str())) break; // a link to a directory: not reported, not gone down (KR16)
                OsPathKind k = os_path_kind(abs.c_str());
                if (k == OsPathKind::Dir) {
                    add_dir(r, rel);
                    sink.emit(FsEventKind::DirAdded, r.id, rel, nullptr);
                    walk_under(r, rel, &sink); // what landed in it before this was read
                } else if (k == OsPathKind::File) {
                    sink.emit(FsEventKind::Added, r.id, rel, nullptr);
                }
                // Neither: gone again already, and its removal follows.
                break;
            }
            case FILE_ACTION_REMOVED:
            case FILE_ACTION_RENAMED_OLD_NAME:
                if (is_known_dir(r, rel)) {
                    drop_dirs(r, rel);
                    sink.emit(FsEventKind::DirRemoved, r.id, rel, nullptr);
                } else {
                    sink.emit(FsEventKind::Removed, r.id, rel, nullptr);
                }
                break;
            case FILE_ACTION_MODIFIED:
                if (!is_known_dir(r, rel)) sink.emit(FsEventKind::Changed, r.id, rel, nullptr); // a directory's listing changed: its entries say what
                break;
            default: break;
            }
        }
        if (!fi->NextEntryOffset) return;
        p += fi->NextEntryOffset;
    }
}

// Everything the OS has finished for one root, reading until a read is still pending.
void poll_root(FsWinRoot& r, FsSink& sink) {
    for (u32 rounds = 0; rounds < 64 && !r.gone; ++rounds) {
        if (!r.pending && !arm(r)) {
            if (!root_still_there(r)) { r.gone = true; sink.emit(FsEventKind::DirRemoved, r.id, nullptr, nullptr); }
            return;
        }
        DWORD bytes = 0;
        if (!GetOverlappedResult(r.handle, &r.ov, &bytes, FALSE)) {
            DWORD e = GetLastError();
            if (e == ERROR_IO_INCOMPLETE) return; // nothing yet
            r.pending = false;
            if (e == ERROR_NOTIFY_ENUM_DIR) { // the OS's buffer filled: look at everything again
                forget_dirs(r);
                walk_under(r, "", nullptr);
                sink.emit(FsEventKind::Rescan, r.id, nullptr, nullptr);
                continue;
            }
            if (!root_still_there(r)) { r.gone = true; sink.emit(FsEventKind::DirRemoved, r.id, nullptr, nullptr); }
            return;
        }
        r.pending = false;
        if (bytes == 0) { // finished with nothing: the same overflow, said differently
            forget_dirs(r);
            walk_under(r, "", nullptr);
            sink.emit(FsEventKind::Rescan, r.id, nullptr, nullptr);
            continue;
        }
        take(r, bytes, sink);
    }
}

} // namespace

const char* fs_native_name() { return "readdirectorychanges"; }
i64         fs_native_fd(FsNative*) { return -1; } // a finished read sets its event: set_wake waits on it

FsNative* fs_native_create() { return mem_push<FsNative>(); }

void fs_native_destroy(FsNative* n) {
    if (!n) return;
    for (FsWinRoot* r : n->roots) close_root(r);
    n->roots.free();
    mem_free(n);
}

bool fs_native_add(FsNative* n, u32 root, const char* dir) {
    usize len = strlen(dir);
    while (len > 1 && (dir[len - 1] == '/' || dir[len - 1] == '\\')) --len;
    FsWinRoot* r = mem_push<FsWinRoot>();
    if (!r) return false;
    r->id  = root;
    r->owner = n;
    r->dir = (char*)mem_alloc(len + 1);
    if (!r->dir) { mem_free(r); return false; }
    memcpy(r->dir, dir, len);
    r->dir[len] = 0;
    wchar_t wdir[KV_WIDE_PATH_MAX];
    if (widen(r->dir, wdir, KV_WIDE_PATH_MAX)) {
        // Sharing everything, delete included: watching a tree must not stop anyone
        // removing or renaming what is in it.
        r->handle = CreateFileW(wdir, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    }
    r->ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    r->buf = mem_alloc_aligned(kBufBytes, 8);
    if (r->handle == INVALID_HANDLE_VALUE || !r->ov.hEvent || !r->buf) { close_root(r); return false; }
    walk_under(*r, "", nullptr); // the directories already there; nothing is said about them
    if (!arm(*r)) { close_root(r); return false; }
    n->roots.push(r);
    watch(*r);
    return true;
}

void fs_native_remove(FsNative* n, u32 root) {
    for (u32 i = 0; i < n->roots.len; ++i) {
        if (n->roots.data[i]->id != root) continue;
        close_root(n->roots.data[i]);
        n->roots.data[i] = n->roots.data[n->roots.len - 1];
        --n->roots.len;
        return;
    }
}

// A root whose wait fired is registered again once its reads are taken; one whose wait has
// not keeps it, on the same event, which the next read's arm resets.
void fs_native_poll(FsNative* n, FsSink& sink) {
    for (FsWinRoot* r : n->roots) {
        if (r->wait && atomic_load(&r->fired, MO_ACQUIRE)) unwatch(*r);
        poll_root(*r, sink);
        watch(*r);
    }
}

bool fs_native_set_wake(FsNative* n, void (*fn)(void* user), void* user) {
    for (FsWinRoot* r : n->roots) unwatch(*r); // no wait reads the old one while it changes
    n->wake = fn;
    n->wake_user = user;
    for (FsWinRoot* r : n->roots) watch(*r);
    return true;
}

} // namespace kv
