// Korvid core: a test's entry on an iOS device and in the Simulator (kv_ios_test_entry).
//
// A test on a device is installed and launched as an application, and FrontBoard kills an
// application that has not finished launching after 20 s of wall-clock time (0x8BADF00D,
// "process-launch watchdog transgression"). A test's plain main never starts UIKit, so to
// FrontBoard it is launching until it exits, and a suite that runs longer is killed part way.
// The device toolchain's test_ldflags make this the entry (ld -e) of every test executable:
// it starts the application, as platform_app_main does for a game, and once launching is done
// calls the test's own main on a thread of its own (8 MB of stack, as the main thread has), and
// ends the process with its code. Not on the main thread: UIKit's loop there must answer a
// scene's changes within 10 s (the scene-update watchdog), which a test that holds it for
// minutes never does.
// Nothing references it otherwise, so a program never links it. Manual retain/release (no ARC).
#import <UIKit/UIKit.h>
#include <pthread.h>
#include <stdlib.h>

// The test's main, by its symbol: C++ lets no program name main itself.
extern "C" int kv_test_main(int argc, char** argv) __asm__("_main");

namespace {
int    g_test_argc;
char** g_test_argv;

void* run_test(void*) {
    exit(kv_test_main(g_test_argc, g_test_argv));
}
} // namespace

// UIKit requires the scene lifecycle: a scene of its own, which a test draws nothing in.
@interface KVTestScene : UIResponder <UIWindowSceneDelegate>
@end
@implementation KVTestScene
@end

@interface KVTestHost : UIResponder <UIApplicationDelegate>
@end

@implementation KVTestHost
- (BOOL)application:(UIApplication*)application didFinishLaunchingWithOptions:(NSDictionary*)options {
    (void)options;
    // No screen lock while the tests run (a lock sends the app to the background, where
    // iOS suspends it): an application may hold the idle timer off while in front.
    application.idleTimerDisabled = YES;
    // After this returns: launching is done, and the test starts from a timer of the loop.
    [self performSelector:@selector(kvRunTest) withObject:nil afterDelay:0.0];
    return YES;
}
- (UISceneConfiguration*)application:(UIApplication*)application
    configurationForConnectingSceneSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options {
    (void)application; (void)options;
    UISceneConfiguration* c = [UISceneConfiguration configurationWithName:@"korvid-test" sessionRole:session.role];
    c.delegateClass = [KVTestScene class];
    return c;
}
- (void)kvRunTest {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 8u << 20);
    pthread_t t;
    if (pthread_create(&t, &a, run_test, nullptr) != 0) exit(kv_test_main(g_test_argc, g_test_argv)); // the main thread, then
    pthread_attr_destroy(&a);
}
@end

extern "C" int kv_ios_test_entry(int argc, char** argv) {
    g_test_argc = argc;
    g_test_argv = argv;
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([KVTestHost class]));
    }
}
