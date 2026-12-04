-- The scripted peer for network tests (net slice 2, N20; Decided 9): a loopback listener and
-- a thread that runs a script against each connection. Only tests name it, so no program
-- links it; it is a module of its own, not in net, so it adds nothing to a program's size.
module "net_peer" {
  deps = { "core", "platform" },
}
