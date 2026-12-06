-- TLS for net's connections (docs/design/net.md, net slices 3 and 5): the OS's TLS behind the
-- queue's stream, client and server. OpenSSL 3 found with dlopen on Linux, SChannel on Windows,
-- the platform's SSLEngine over JNI on Android (src/android: nothing linked for it),
-- Network.framework on macOS and iOS (a backend that owns the connection: src/apple/). A
-- program that asks for TLS names this beside net; one that does not carries none of it
-- (net slice 3, Decided 1). The certificates its tests use are made by
-- tests/data/make-certs.sh and checked in.
module "net_tls" {
  deps          = { "core", "platform", "net" },
  external      = { network = { ">=1", platforms = { "macos", "ios", "iossim" } } },
  engine_module = true,
  test_deps     = { "net_peer", "cli" }, -- the relay the fault tests put between our two ends; /net's tree
  test_files    = { "modules/net_tls/tests/data/root.pem", "modules/net_tls/tests/data/root2.pem",
                    "modules/net_tls/tests/data/server.p12", "modules/net_tls/tests/data/server-chain.p12",
                    "modules/net_tls/tests/data/server-rsa.p12", "modules/net_tls/tests/data/expired.p12",
                    "modules/net_tls/tests/data/future.p12", "modules/net_tls/tests/data/other-name.p12",
                    "modules/net_tls/tests/data/self.p12", "modules/net_tls/tests/data/inter.pem",
                    "modules/net_tls/tests/data/client.p12", "modules/net_tls/tests/data/client-other.p12",
                    "modules/net_tls/tests/data/pins.txt" },
}
