-- TLS for net's connections (docs/design/net.md, net slice 3): the OS's TLS behind the queue's
-- stream, client and server. OpenSSL 3 found with dlopen on Linux, SChannel on Windows. A
-- program that asks for TLS names this beside net; one that does not carries none of it
-- (net slice 3, Decided 1). Milestone 1 builds the seam in net; the backends come after.
module "net_tls" {
  deps          = { "core", "platform", "net" },
  engine_module = true,
}
