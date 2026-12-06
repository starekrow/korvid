-- An HTTP/1.1 client (docs/design/net.md, net slice 4): requests on the I/O queue, run on
-- the net thread as a guest of net's, and a blocking twin for tools. The machine at its
-- heart reads a response from buffers alone, held to a table at every split and a fuzzer.
-- A program that asks for https names net_tls in its deps.
module "http" {
  deps          = { "core", "platform", "idna", "inflate", "net" },
  engine_module = true,
  test_deps     = { "net_peer", "net_tls" }, -- the scripted peer the tests talk to; TLS for https, with net_tls's test certificates
  test_files    = { "modules/net_tls/tests/data/root.pem", "modules/net_tls/tests/data/server.p12" }, -- those certificates, on a device
}
