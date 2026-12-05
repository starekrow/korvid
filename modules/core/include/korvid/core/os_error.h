// Korvid core: what an OS error is called. Every blocking call in the engine that can fail
// says why with an errno value (the platform module translates Windows' own), in a last
// `i32* err` or a completion's `error`. The numbers are this OS's C library's: ENOENT is 2
// everywhere, but a refused connection is 111 on Linux, 61 on Apple's and 107 on Windows.
// So code names an error and never writes its number: Err's names are the common ones,
// each the local value, and compare with any `err` the engine hands back:
//
//     if (c.error == Err::NotFound) ...          switch (err) { case Err::Denied: ...
//
// Not every failure has an errno: a host name that does not exist is the resolver's answer,
// in a numbering of its own on each OS. Those are Err's own, numbered from Err::Own, above
// any OS's errno and any Windows socket error, and the same number everywhere.
//
// A number is good inside one run of one program. What is saved, sent or logged for
// another machine is the name (os_error_name) or the words (os_error_text).
#pragma once
#include "korvid/core/types.h"
#include <errno.h>

namespace kv {

namespace Err {
enum : i32 {
    None         = 0,
    NotFound     = ENOENT,       // no such file, directory, entry or program
    Denied       = EACCES,       // no permission
    Exists       = EEXIST,       // already there
    NotDir       = ENOTDIR,      // something on the way is not a directory
    IsDir        = EISDIR,       // a directory where a file was wanted
    NotEmpty     = ENOTEMPTY,    // a directory with something in it
    NameTooLong  = ENAMETOOLONG,
    CrossDevice  = EXDEV,        // a rename across file systems
    NoSpace      = ENOSPC,       // the disk is full
    ReadOnly     = EROFS,        // a place that cannot be written: a read-only file system or mount
    TooBig       = EFBIG,        // larger than a cap allows: a zip entry past its mount's caps
    TooManyOpen  = EMFILE,
    Busy         = EBUSY,
    Io           = EIO,          // the device failed, or the data ended early
    Malformed    = EILSEQ,       // data that is not what it should be: a bad zip, a failed CRC
    Invalid      = EINVAL,       // an argument the call refuses
    BadHandle    = EBADF,        // a handle that is closed, stale or of the wrong kind
    NoMemory     = ENOMEM,
    NotSupported = ENOTSUP,      // not on this OS
    Cancelled    = ECANCELED,
    WouldBlock   = EWOULDBLOCK,  // asked without waiting, and it would have to wait (a lock taken)
    Again        = EAGAIN,       // the same number as WouldBlock on POSIX, its own on Windows
    Interrupted  = EINTR,
    TimedOut     = ETIMEDOUT,
    Pipe         = EPIPE,        // written to with nobody reading
    AddrInUse    = EADDRINUSE,   // the port is taken
    Refused      = ECONNREFUSED, // nobody is listening there
    Reset        = ECONNRESET,   // the peer went away without closing
    NotConnected = ENOTCONN,
    Unreachable  = EHOSTUNREACH,

    Own          = 1 << 20,      // where Err's own begin: no errno is behind what follows
    NoName       = Own + 1,      // no such host: the name does not exist, or has no address of the family asked for
    // TLS (net, net_tls): what failed in a secure connection, the same on every OS.
    NoTls        = Own + 2,      // no TLS here: the system library missing (Linux), or net_tls not linked
    TlsUntrusted = Own + 3,      // no path from the peer's certificate to a trusted root
    TlsExpired   = Own + 4,      // a certificate in the chain is expired, or not valid yet
    TlsName      = Own + 5,      // the certificate is for another name
    TlsPin       = Own + 6,      // no key in the chain is one of the pins
    TlsIdentity  = Own + 7,      // the peer refused this end's certificate, or wanted one and had none
    TlsProtocol  = Own + 8,      // the peer is not speaking TLS, or broke it: a bad record, no version in common
    TlsTruncated = Own + 9,      // the connection ended without TLS's close: what came may be cut short
    // HTTP (http): an exchange that had no coherent answer, past what the names above say.
    HttpTruncated = Own + 10,    // the connection ended inside a head, or a body whose length was stated
    HttpRedirect = Own + 11,     // a redirect that may not be followed, or one too many
    HttpProxy    = Own + 12,     // the proxy refused the request, or wants credentials
    HashMismatch = Own + 13,     // the content is whole and is not the one asked for
};
} // namespace Err

// The words for an errno value or one of Err's own: "no such file or directory", "address in use". The same
// text on every platform, lower case, no full stop; never null. A value it has no words
// for is "error N", in a buffer that is the calling thread's until its next such call. 0 is
// "no error".
const char* os_error_text(i32 err);
// Err's name for it, the same on every platform: "NotFound", "Refused"; "None" for 0. For
// what leaves the process (a save, a wire, a log read elsewhere). A value Err does not
// name is "Error".
const char* os_error_name(i32 err);

} // namespace kv
