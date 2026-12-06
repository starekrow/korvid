// Korvid http: files (net slice 4, H12, Decided 2). A download lands whole: written to
// `<path>.part` beside it, hashed as it is written, synced, then renamed over the path, so a
// reader sees the old file or the new one and a failure leaves the path untouched. The
// writes, the hash, the fsync and the rename, and a file body's reads, run on a thread of
// http's own: an fsync is tens of milliseconds on a good day and seconds on a bad one, and
// SHA-256 of a large patch is seconds of CPU, neither of which may sit in the net thread's
// pass. The net thread hands the file thread 64 KiB blocks, 16 in all; none free is the
// backpressure, and the socket is not read meanwhile.
#include "http_internal.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/os_thread.h"
#include "korvid/net/guest.h"
#include <string.h>

namespace kv {

// ---- landing ----------------------------------------------------------------------------------

namespace {

void names_of(const char* p, PathBuf& part, PathBuf& record) {
    part.set(p);
    part.append(".part");
    record.set(part.c_str());
    record.append(".kv");
}

// The part's first `n` bytes into the hash: false with *err if they are not all there.
bool hash_prefix(const char* part, u64 n, Sha256& sha, i32* err) {
    IoFileReader r;
    if (!r.open(part)) { *err = r.error ? r.error : (i32)Err::Io; r.close(); return false; }
    bool ok = r.size == n;
    if (!ok) *err = Err::Malformed;
    u8 buf[16 * 1024];
    for (u64 at = 0; ok && at < n;) {
        u32 k = n - at < sizeof buf ? (u32)(n - at) : (u32)sizeof buf;
        i64 got = r.read_at(buf, k, at);
        if (got <= 0) { *err = got < 0 ? r.error : (i32)Err::Malformed; ok = false; break; }
        sha.update(buf, (usize)got);
        at += (u64)got;
    }
    r.close();
    return ok;
}

} // namespace

bool HttpLand::open(const char* p, i32* err, u64 from) {
    path.set(p);
    names_of(p, part, record);
    sha.init();
    size = 0;
    if (from) {
        // Resumed: what is there is the first `from` bytes, hashed before any more are written.
        if (!hash_prefix(part.c_str(), from, sha, err)) return false;
        if (!w.open_append(part.c_str())) { *err = w.error ? w.error : (i32)Err::Io; w.close(); return false; }
        size = from;
    } else {
        io_remove(record.c_str()); // a part started over: an old record would say otherwise
        if (!w.open(part.c_str())) { *err = w.error ? w.error : (i32)Err::Io; w.close(); return false; }
    }
    open_ = true;
    return true;
}

bool HttpLand::write(const void* data, usize n, i32* err) {
    if (!w.write(data, n)) { *err = w.error ? w.error : (i32)Err::Io; return false; }
    sha.update(data, n);
    size += n;
    return true;
}

bool HttpLand::finish(bool sync, const u8* expect, u8 hash[32], i32* err, HttpStage* stage, const char** why) {
    *stage = HttpStage::Sink;
    bool ok = !sync || w.sync();
    if (!ok) *why = "the file could not be synced";
    if (!w.close() && ok) { ok = false; *why = "the file could not be written"; }
    open_ = false;
    if (!ok) { *err = w.error ? w.error : (i32)Err::Io; io_remove(part.c_str()); io_remove(record.c_str()); return false; }
    sha.finish(hash);
    if (expect && memcmp(expect, hash, 32) != 0) {
        *stage = HttpStage::Hash;
        *err = Err::HashMismatch;
        *why = "the body does not match its hash";
        io_remove(part.c_str());
        io_remove(record.c_str());
        return false;
    }
    i32 e = 0;
    if (!io_rename(part.c_str(), path.c_str(), &e)) {
        *err = e ? e : (i32)Err::Io;
        *why = "the part could not be renamed over the file";
        io_remove(part.c_str());
        io_remove(record.c_str());
        return false;
    }
    io_remove(record.c_str());
    if (sync) {
        LocalPath dir;
        const char* slash = strrchr(path.c_str(), '/');
        if (slash) dir.set(path.c_str(), (usize)(slash - path.c_str()));
        else dir.set(".");
        io_sync_dir(dir.empty() ? "/" : dir.c_str());
    }
    return true;
}

void HttpLand::abort() {
    if (!open_) return;
    w.close();
    open_ = false;
    io_remove(part.c_str());
    io_remove(record.c_str());
}

bool HttpLand::keep(const char* url, const char* validator, u64 total, bool sync) {
    if (!open_) return false;
    if (!size) { abort(); return false; }
    // The part first, on the disk, then the record that says what it is: a record never
    // speaks for bytes that are not there.
    bool ok = !sync || w.sync();
    ok = w.close() && ok;
    open_ = false;
    PathBuf text;
    http_resume_write(text, url, validator, total);
    LocalPath tmp;
    tmp.set(record.c_str());
    tmp.append(".new");
    ok = ok && io_write_file(tmp.c_str(), text.c_str(), text.len()) && io_rename(tmp.c_str(), record.c_str());
    text.free();
    if (!ok) {
        io_remove(tmp.c_str());
        io_remove(part.c_str());
        io_remove(record.c_str());
        return false;
    }
    return true;
}

bool HttpLand::probe(const char* path, const char* url, HttpResume* out) {
    *out = HttpResume{};
    LocalPath part, record;
    names_of(path, part, record);
    IoBytes b;
    if (!io_read_file(record.c_str(), &b)) return false;
    bool ok = http_resume_read(b.data, b.size, url, out);
    b.free();
    IoStat st;
    ok = ok && io_stat_file(part.c_str(), &st) && st.is_file() && st.size > 0 && (!out->total || st.size <= out->total);
    if (!ok) { *out = HttpResume{}; return false; }
    out->have = st.size;
    return true;
}

void HttpLand::forget(const char* path) {
    LocalPath part, record;
    names_of(path, part, record);
    io_remove(part.c_str());
    io_remove(record.c_str());
}

// ---- the file thread ----------------------------------------------------------------------

struct HttpBlk {
    u8* data;
    u32 len;
};

struct HttpJob {
    HttpFiles*   f = nullptr;
    bool         sink = false;   // a File sink's landing; else a file body's reading
    PathBuf      path;           // plain data, as the record is (mem_push): job_free gives the bytes back
    bool         sync = true;
    bool         has_expect = false;
    u8           expect[32] = {};
    u64          from = 0;       // a sink resumed: the part's bytes there already
    bool         probe = false;  // only the record and the part looked at (resume)
    bool         forget = false; // only the part and its record removed
    PathBuf      url;            // a probe's; a sink's that may be kept on a cut (else empty)
    char         validator[kHttpValidatorMax] = {};
    u64          total = 0;
    // Under the lock.
    Array<HttpBlk> todo;         // a sink's blocks, in order
    Array<HttpBlk> ready;        // a body's blocks read ahead
    u32          next = 0;       // ready's first not handed out
    bool         finish_req = false, rewind_req = false, abort_req = false, keep_req = false, dropped = false;
    HttpResume   resume;         // a probe's finding
    HttpJobState state = HttpJobState::Pending;
    i32          err = 0;
    HttpStage    stage = HttpStage::None;
    const char*  why = "";
    u64          size = 0;
    u8           hash[32] = {};
    // The thread's own.
    bool         opened = false;
    bool         checked = false; // a body read to its size, and checked not to have grown
    HttpLand     land;
    IoFileReader rd;
    u64          pos = 0;
};

struct HttpFiles {
    IoQueue*       q = nullptr;
    OsMutex        lock;
    OsCond         cond;
    OsThread       thread;
    bool           started = false;
    bool           quit = false;
    bool           dirty = false;
    Array<HttpJob*> jobs;
    Array<u8*>     free_blocks;
    u32            blocks = 0;  // made
};

namespace {

constexpr u32 kAhead = 4; // a body's blocks read ahead

void job_free(HttpJob* j) {
    j->todo.free();
    j->ready.free();
    j->path.free();
    j->url.free();
    j->land.free();
    mem_free(j);
}

// Under the lock.
void give_back(HttpFiles& f, u8* b) { f.free_blocks.push(b); }

void fail(HttpJob& j, i32 err, HttpStage stage, const char* why) {
    j.state = HttpJobState::Failed;
    j.err = err ? err : (i32)Err::Io;
    j.stage = stage;
    j.why = why;
}

// One step of a job, the lock held on entry and on return. True if anything moved.
bool job_step(HttpFiles& f, HttpJob& j) {
    if (j.dropped) return false;
    if (!j.sink && j.rewind_req && j.state != HttpJobState::Failed) {
        // A body from its start again (a resend, a 307): what was read ahead given back.
        j.rewind_req = false;
        for (u32 k = j.next; k < j.ready.len; ++k) give_back(f, j.ready[k].data); // those before next are the net thread's
        j.ready.clear();
        j.next = 0;
        j.pos = 0;
        j.checked = false;
        if (j.state == HttpJobState::Done) j.state = HttpJobState::Open;
        return true;
    }
    if (j.state == HttpJobState::Failed || j.state == HttpJobState::Done) {
        for (const HttpBlk& b : j.todo) give_back(f, b.data);
        j.todo.clear();
        return false;
    }
    if (j.forget || j.probe) {
        // Once, whatever else is asked: a forget the request waits on must happen.
        LocalPath path, url;
        path.set(j.path.c_str());
        url.set(j.url.c_str());
        bool forget = j.forget;
        os_mutex_unlock(&f.lock);
        HttpResume r;
        if (forget) HttpLand::forget(path.c_str());
        else HttpLand::probe(path.c_str(), url.c_str(), &r);
        os_mutex_lock(&f.lock);
        j.resume = r;
        j.opened = true;
        j.state = HttpJobState::Done;
        return true;
    }
    if (j.abort_req || (j.keep_req && j.opened && !j.todo.len)) { // a keep opens the part and writes what was put first
        // The request ended without its file: the part removed (or, a cut that may be
        // resumed, kept with its record) before the completion is posted, so a request for
        // the same path made after it never loses its own part.
        for (const HttpBlk& b : j.todo) give_back(f, b.data);
        j.todo.clear();
        bool keep = j.keep_req && !j.abort_req && !j.url.empty();
        LocalPath url;
        url.set(j.url.c_str());
        char validator[kHttpValidatorMax];
        memcpy(validator, j.validator, sizeof validator);
        u64 total = j.total;
        bool sync = j.sync;
        os_mutex_unlock(&f.lock);
        bool kept = keep && j.land.keep(url.c_str(), validator, total, sync);
        if (!kept) j.land.abort();
        j.rd.close();
        os_mutex_lock(&f.lock);
        j.opened = true;
        fail(j, Err::Cancelled, HttpStage::Sink, kept ? "the request ended; the part is kept to resume" : "the request ended");
        return true;
    }
    if (!j.opened) {
        LocalPath path;
        path.set(j.path.c_str());
        u64 from = j.from;
        os_mutex_unlock(&f.lock);
        i32 err = 0;
        bool ok;
        u64 size = 0;
        if (j.sink) ok = j.land.open(path.c_str(), &err, from);
        else { ok = j.rd.open(path.c_str()); err = j.rd.error; size = j.rd.size; }
        os_mutex_lock(&f.lock);
        j.opened = true;
        if (!ok) {
            KV_INFO("http", "%s %s: %s", j.sink ? "the download's part" : "the body's file", path.c_str(), os_error_name(err));
            if (j.sink && from && err == Err::Malformed) {
                os_mutex_unlock(&f.lock);
                HttpLand::forget(path.c_str()); // not what its record said: nothing to resume
                os_mutex_lock(&f.lock);
                fail(j, err, HttpStage::Sink, "the part is not the size its record said");
            } else {
                fail(j, err, j.sink ? HttpStage::Sink : HttpStage::Send, j.sink ? "the file could not be made" : "the body's file could not be opened");
            }
        } else {
            j.size = size;
            j.state = HttpJobState::Open;
        }
        return true;
    }
    if (j.sink) {
        if (j.todo.len) {
            HttpBlk b = j.todo[0];
            for (u32 i = 1; i < j.todo.len; ++i) j.todo[i - 1] = j.todo[i];
            j.todo.pop();
            os_mutex_unlock(&f.lock);
            i32 err = 0;
            bool ok = j.land.write(b.data, b.len, &err);
            os_mutex_lock(&f.lock);
            give_back(f, b.data);
            if (!ok) {
                // A full disk is a cut like any other: kept to resume when it may be.
                bool kept = false;
                if (err == Err::NoSpace && !j.url.empty()) {
                    LocalPath url;
                    url.set(j.url.c_str());
                    char validator[kHttpValidatorMax];
                    memcpy(validator, j.validator, sizeof validator);
                    u64 total = j.total;
                    bool sync = j.sync;
                    os_mutex_unlock(&f.lock);
                    kept = j.land.keep(url.c_str(), validator, total, sync);
                    os_mutex_lock(&f.lock);
                }
                if (!kept) j.land.abort();
                fail(j, err, HttpStage::Sink, err == Err::NoSpace ? (kept ? "the disk is full; the part is kept to resume" : "the disk is full") : "the file could not be written");
            }
            return true;
        }
        if (j.finish_req) {
            bool sync = j.sync;
            const u8* expect = j.has_expect ? j.expect : nullptr;
            os_mutex_unlock(&f.lock);
            u8 hash[32];
            i32 err = 0;
            HttpStage stage = HttpStage::None;
            const char* why = "";
            bool ok = j.land.finish(sync, expect, hash, &err, &stage, &why);
            os_mutex_lock(&f.lock);
            memcpy(j.hash, hash, 32);
            j.size = j.land.size; // the file's: a resumed one's whole
            if (ok) j.state = HttpJobState::Done;
            else fail(j, err, stage, why);
            return true;
        }
        return false;
    }
    // A body: read ahead.
    if (j.next == j.ready.len && j.next) { j.ready.clear(); j.next = 0; }
    if (j.pos < j.size && j.ready.len - j.next < kAhead) {
        u8* b = nullptr;
        if (f.free_blocks.len) { b = f.free_blocks.last(); f.free_blocks.pop(); }
        else if (f.blocks < kHttpBlocks) { b = (u8*)mem_alloc(kHttpBlock); if (b) ++f.blocks; }
        if (!b) return false; // the net thread gives one back, and says so
        u64 at = j.pos;
        u32 want = j.size - at < kHttpBlock ? (u32)(j.size - at) : kHttpBlock;
        os_mutex_unlock(&f.lock);
        u32 got = 0;
        i64 n = 1;
        while (got < want && n > 0) { n = j.rd.read_at(b + got, want - got, at + got); if (n > 0) got += (u32)n; }
        os_mutex_lock(&f.lock);
        if (n < 0 || got < want) {
            give_back(f, b);
            fail(j, n < 0 ? j.rd.error : (i32)Err::Io, HttpStage::Send, n < 0 ? "the body's file could not be read" : "the body's file changed size under the send");
            return true;
        }
        j.ready.push(HttpBlk{b, got});
        j.pos += got;
        return true;
    }
    if (j.pos == j.size && !j.checked) {
        j.checked = true;
        u64 at = j.size;
        os_mutex_unlock(&f.lock);
        u8 one;
        i64 n = j.rd.read_at(&one, 1, at);
        os_mutex_lock(&f.lock);
        if (n != 0) fail(j, n < 0 ? j.rd.error : (i32)Err::Io, HttpStage::Send, n < 0 ? "the body's file could not be read" : "the body's file changed size under the send");
        else j.state = HttpJobState::Done; // read to its size, and no further
        return true;
    }
    return false;
}

void files_main(void* arg) {
    HttpFiles& f = *(HttpFiles*)arg;
    os_mutex_lock(&f.lock);
    for (;;) {
        while (!f.quit && !f.dirty) os_cond_wait(&f.cond, &f.lock);
        if (f.quit) break;
        f.dirty = false;
        bool moved = false;
        for (u32 i = 0; i < f.jobs.len;) {
            HttpJob* j = f.jobs[i];
            if (j->dropped) {
                for (const HttpBlk& b : j->todo) give_back(f, b.data);
                for (u32 k = j->next; k < j->ready.len; ++k) give_back(f, j->ready[k].data);
                os_mutex_unlock(&f.lock);
                j->land.abort();
                j->rd.close();
                os_mutex_lock(&f.lock);
                f.jobs[i] = f.jobs.last();
                f.jobs.pop();
                job_free(j);
                moved = true;
                continue;
            }
            // A few steps a job a round, so one big download does not hold the others back.
            for (u32 k = 0; k < 4 && job_step(f, *j); ++k) moved = true;
            ++i;
        }
        if (moved) {
            f.dirty = true; // look again before sleeping: a step may have made room for another
            os_mutex_unlock(&f.lock);
            net_guest_wake(*f.q);
            os_mutex_lock(&f.lock);
        }
    }
    os_mutex_unlock(&f.lock);
}

void poke(HttpFiles& f) {
    f.dirty = true;
    os_cond_signal(&f.cond);
}

// A job's record, or null (logged): each caller fails its exchange on null, as for a file
// thread that would not start.
HttpJob* job_new(HttpFiles* f) {
    HttpJob* j = mem_push<HttpJob>();
    if (!j) { KV_ERROR("http", "no memory for a file job"); return nullptr; }
    j->f = f;
    return j;
}

HttpJob* job_add(HttpFiles* f, HttpJob* j) {
    os_mutex_lock(&f->lock);
    if (!f->started) {
        f->started = os_thread_start(&f->thread, files_main, f, "http files");
        if (!f->started) { os_mutex_unlock(&f->lock); job_free(j); KV_ERROR("http", "the file thread could not be started"); return nullptr; }
    }
    f->jobs.push(j);
    poke(*f);
    os_mutex_unlock(&f->lock);
    return j;
}

} // namespace

HttpFiles* http_files_make(IoQueue* q) {
    HttpFiles* f = mem_push<HttpFiles>();
    if (!f) return nullptr;
    f->q = q;
    os_mutex_init(&f->lock);
    os_cond_init(&f->cond);
    return f;
}

void http_files_free(HttpFiles* f) {
    if (!f) return;
    os_mutex_lock(&f->lock);
    f->quit = true;
    os_cond_signal(&f->cond);
    os_mutex_unlock(&f->lock);
    if (f->started) os_thread_join(&f->thread);
    for (HttpJob* j : f->jobs) {
        j->land.abort();
        j->rd.close();
        for (const HttpBlk& b : j->todo) mem_free(b.data);
        for (u32 k = j->next; k < j->ready.len; ++k) mem_free(j->ready[k].data);
        job_free(j);
    }
    for (u8* b : f->free_blocks) mem_free(b);
    f->jobs.free();
    f->free_blocks.free();
    os_cond_destroy(&f->cond);
    os_mutex_destroy(&f->lock);
    mem_free(f);
}

HttpJob* http_job_sink(HttpFiles* f, const char* path, bool sync, const u8* expect, u64 from, const char* url, const char* validator, u64 total) {
    HttpJob* j = job_new(f);
    if (!j) return nullptr;
    j->sink = true;
    j->path.set(path);
    j->sync = sync;
    j->from = from;
    if (expect) { j->has_expect = true; memcpy(j->expect, expect, 32); }
    if (url && validator && *validator) {
        j->url.set(url);
        format(j->validator, sizeof j->validator, "%s", validator);
        j->total = total;
    }
    return job_add(f, j);
}

HttpJob* http_job_probe(HttpFiles* f, const char* path, const char* url) {
    HttpJob* j = job_new(f);
    if (!j) return nullptr;
    j->probe = true;
    j->path.set(path);
    j->url.set(url);
    return job_add(f, j);
}

HttpJob* http_job_forget(HttpFiles* f, const char* path) {
    HttpJob* j = job_new(f);
    if (!j) return nullptr;
    j->forget = true;
    j->path.set(path);
    return job_add(f, j);
}

HttpResume http_job_resume(HttpJob* j) {
    os_mutex_lock(&j->f->lock);
    HttpResume r = j->resume;
    os_mutex_unlock(&j->f->lock);
    return r;
}

void http_job_keep(HttpJob* j) {
    os_mutex_lock(&j->f->lock);
    j->keep_req = true;
    poke(*j->f);
    os_mutex_unlock(&j->f->lock);
}

HttpJob* http_job_body(HttpFiles* f, const char* path) {
    HttpJob* j = job_new(f);
    if (!j) return nullptr;
    j->path.set(path);
    return job_add(f, j);
}

u8* http_job_block(HttpFiles* f) {
    os_mutex_lock(&f->lock);
    u8* b = nullptr;
    if (f->free_blocks.len) { b = f->free_blocks.last(); f->free_blocks.pop(); }
    else if (f->blocks < kHttpBlocks) { b = (u8*)mem_alloc(kHttpBlock); if (b) ++f->blocks; }
    os_mutex_unlock(&f->lock);
    return b;
}

void http_job_unblock(HttpFiles* f, u8* block) {
    if (!block) return;
    os_mutex_lock(&f->lock);
    give_back(*f, block);
    poke(*f);
    os_mutex_unlock(&f->lock);
}

void http_job_put(HttpJob* j, u8* block, u32 len) {
    HttpFiles* f = j->f;
    os_mutex_lock(&f->lock);
    if (len && j->state != HttpJobState::Failed) j->todo.push(HttpBlk{block, len});
    else give_back(*f, block);
    poke(*f);
    os_mutex_unlock(&f->lock);
}

void http_job_finish(HttpJob* j) {
    os_mutex_lock(&j->f->lock);
    j->finish_req = true;
    poke(*j->f);
    os_mutex_unlock(&j->f->lock);
}

u32 http_job_next(HttpJob* j, u8** block) {
    os_mutex_lock(&j->f->lock);
    u32 n = 0;
    *block = nullptr;
    if (j->next < j->ready.len && !j->rewind_req) { // none from before a rewind
        *block = j->ready[j->next].data;
        n = j->ready[j->next].len;
        ++j->next;
        poke(*j->f); // room to read ahead
    }
    os_mutex_unlock(&j->f->lock);
    return n;
}

void http_job_abort(HttpJob* j) {
    os_mutex_lock(&j->f->lock);
    j->abort_req = true;
    poke(*j->f);
    os_mutex_unlock(&j->f->lock);
}

void http_job_rewind(HttpJob* j) {
    os_mutex_lock(&j->f->lock);
    j->rewind_req = true;
    poke(*j->f);
    os_mutex_unlock(&j->f->lock);
}

HttpJobState http_job_state(HttpJob* j, u64* size, u8 hash[32], i32* err, HttpStage* stage, const char** why) {
    os_mutex_lock(&j->f->lock);
    HttpJobState st = j->state;
    if (size) *size = j->size;
    if (hash) memcpy(hash, j->hash, 32);
    if (err) *err = j->err;
    if (stage) *stage = j->stage;
    if (why) *why = j->why;
    os_mutex_unlock(&j->f->lock);
    return st;
}

void http_job_drop(HttpJob* j) {
    if (!j) return;
    os_mutex_lock(&j->f->lock);
    j->dropped = true;
    poke(*j->f);
    os_mutex_unlock(&j->f->lock);
}

} // namespace kv
