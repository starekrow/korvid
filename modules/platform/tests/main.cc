#include "korvid/core/test.h"

void test_io(kv::TestCtx&);
void test_io_write(kv::TestCtx&);
void test_io_budget(kv::TestCtx&);
void test_io_mounts(kv::TestCtx&);
void test_io_make_dirs(kv::TestCtx&);
void test_io_remove_tree(kv::TestCtx&);
void test_io_now(kv::TestCtx&);
void test_io_tasks(kv::TestCtx&);
void test_io_long_ranged_stat(kv::TestCtx&);
void test_io_errors(kv::TestCtx&);
void test_io_take(kv::TestCtx&);
void test_io_owners(kv::TestCtx&);
void test_io_blocking_in_ticks(kv::TestCtx&);
void test_io_lock(kv::TestCtx&);
void test_os_handles(kv::TestCtx&);
void test_alert(kv::TestCtx&);
void test_io_make_dirs_deep(kv::TestCtx&);
void test_user_dirs(kv::TestCtx&);
void test_wtf8(kv::TestCtx&);
void test_io_list_dir(kv::TestCtx&);
void test_net(kv::TestCtx&);
void test_net_write_now(kv::TestCtx&);
void test_net_blocking(kv::TestCtx&);
void test_net_waiting_on_nothing(kv::TestCtx&);
void test_net_unix(kv::TestCtx&);
void test_fs_watch(kv::TestCtx&);
void test_process(kv::TestCtx&);
void test_settings(kv::TestCtx&);
void test_wait(kv::TestCtx&);
// D-Bus (dbus.h, engine slice 14 D1): the wire format, fuzzed, and the connection.
void test_names(kv::TestCtx&);
void test_wire(kv::TestCtx&);
void test_messages(kv::TestCtx&);
void test_fuzz(kv::TestCtx&);
void test_fake_bus(kv::TestCtx&);
void test_private_bus(kv::TestCtx&);
void test_session_bus(kv::TestCtx&);
void test_keep_awake(kv::TestCtx&);
void test_sleep(kv::TestCtx&);
int  settings_child(int argc, char** argv);
#include <string.h>

int main(int argc, char** argv) {
    // A child the settings test runs: this binary, setting a value and leaving.
    if (argc > 1 && !strcmp(argv[1], "--settings-child")) return settings_child(argc, argv);
    kv::TestCtx c;
    test_io(c);
    test_io_write(c);
    test_io_budget(c);
    test_io_mounts(c);
    test_io_make_dirs(c);
    test_io_remove_tree(c);
    test_io_now(c);
    test_io_tasks(c);
    test_io_long_ranged_stat(c);
    test_io_errors(c);
    test_io_take(c);
    test_io_owners(c);
    test_io_blocking_in_ticks(c);
    test_io_lock(c);
    test_os_handles(c);
    test_alert(c);
    test_io_make_dirs_deep(c);
    test_user_dirs(c);
    test_wtf8(c);
    test_io_list_dir(c);
    test_net(c);
    test_net_write_now(c);
    test_net_blocking(c);
    test_net_waiting_on_nothing(c);
    test_net_unix(c);
    test_fs_watch(c);
    test_process(c);
    test_settings(c);
    test_wait(c);
    test_names(c);
    test_wire(c);
    test_messages(c);
    test_fuzz(c);
    test_fake_bus(c);
    test_private_bus(c);
    test_session_bus(c);
    test_keep_awake(c);
    test_sleep(c);
    return kv::test_report(c, "platform_tests");
}
