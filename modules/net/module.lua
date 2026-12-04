-- Connections on the I/O queue (docs/design/net.md, net slice 2): one thread, started at the
-- first request, does everything about the network that takes time (lookups, connects,
-- accepts, every send and receive), and a program asks and is answered on the queue it
-- already reaps for files. idna, so a name as people write it is looked up as DNS has it.
module "net" {
  deps          = { "core", "platform", "idna" },
  engine_module = true,
  test_deps     = { "net_peer" }, -- the scripted peer the tests talk to
}
