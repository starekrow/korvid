-- An HTTP/1.1 client (docs/design/net.md, net slice 4). Milestone 1 is the machine with no
-- network: URLs, the request written, the response read (framing, chunked, the codings, the
-- caps), held to a table of responses at every split and to a fuzzer. The queue's provider,
-- the guest on the net thread, the pool, the sinks and the blocking twins come after it,
-- and with them `net` in deps.
module "http" {
  deps = { "core", "platform", "idna", "inflate" },
}
