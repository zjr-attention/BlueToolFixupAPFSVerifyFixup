// BlueToolFixupAPFSVerifyFixup: single watchdog daemon (all logic here).
//
// One LaunchDaemon, one binary, no shell scripts. Runs as root
// (KeepAlive) and every WATCHDOG_INTERVAL_SECONDS (default 30):
//   1. Watches the IORegistry root property
//      BlueToolFixupAPFSVerifyWatchdogEnabled, published by the kext in
//      apfsVerifyFixupStart() / publishDiagnostics().
//   2. When the property is 1, checks bluetoothd's physical footprint via
//      `footprint` (RSS understates the leak: dirty MALLOC_TINY pages sit
//      in swap). When it exceeds WATCHDOG_THRESHOLD_KIB (default 51200),
//      confirmed twice WATCHDOG_CONFIRM_DELAY seconds apart, and
//      `system_profiler SPBluetoothDataType` shows no device in the
//      Connected: section, it restarts bluetoothd with `killall`
//      (launchd restarts it within 3 seconds).
//   3. When the property is absent (kext unloaded, e.g. reboot without it)
//      a miss counter is incremented; after WATCHDOG_BOOTOUT_AFTER_MISSES
//      (default 3) consecutive misses the daemon boots itself out with
//      launchctl bootout, so no watchdog survives the driver.
//
// The IOKitLib property-notification API only covers new IOService
// registrations, not property changes on an existing entry, so the helper
// polls the root entry with IORegistryEntryCreateCFProperty (a root-only
// read, ~0.01s) and acts only on transitions.
//
// Build: clang -framework Foundation -framework IOKit -framework CoreFoundation Helper/watchdog-helper.m -o /usr/local/bin/bluetoothd-watchdog
#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>
#import <IOKit/IOKitLib.h>
#import <stdlib.h>
#import <string.h>
#import <unistd.h>

#define kWatchdogProperty @"BlueToolFixupAPFSVerifyWatchdogEnabled"
#define kWatchdogLabel @"com.zjr-attention.BlueToolFixupAPFSVerifyFixup.bluetoothd-watchdog"
#define kWatchdogPlist @"/Library/LaunchDaemons/com.zjr-attention.BlueToolFixupAPFSVerifyFixup.bluetoothd-watchdog.plist"

static int runProgram(const char *path, const char *args[], int count) {
    pid_t pid = fork();
    if (pid == 0) {
        char **argv = calloc(count + 2, sizeof(char *));
        argv[0] = (char *)path;
        for (int i = 0; i < count; i++) argv[i + 1] = (char *)args[i];
        argv[count + 1] = NULL;
        execv(path, argv);
        _exit(127);
    }
    if (pid > 0) {
        int status;
        while (waitpid(pid, &status, 0) < 0) { /* retry */ }
        return WIFEXITED(status) ? WEXITSTATUS(status) : 127;
    }
    return 127;
}

static void bootoutSelf(void) {
    const char *args[] = {"bootout", "system", (const char *)[kWatchdogPlist UTF8String]};
    runProgram("/bin/launchctl", args, 3);
}

static NSString *capture(const char *path, const char *args[], int count) {
    int pipefd[2];
    if (pipe(pipefd) != 0) return @"";
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[0]); close(pipefd[1]);
        char **argv = calloc(count + 2, sizeof(char *));
        argv[0] = (char *)path;
        for (int i = 0; i < count; i++) argv[i + 1] = (char *)args[i];
        argv[count + 1] = NULL;
        execv(path, argv);
        _exit(127);
    }
    close(pipefd[1]);
    NSMutableData *data = [NSMutableData data];
    char buf[4096];
    ssize_t n;
    while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) [data appendBytes:buf length:(NSUInteger)n];
    close(pipefd[0]);
    if (pid > 0) { int status; while (waitpid(pid, &status, 0) < 0) { /* retry */ } }
    return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] ?: @"";
}

static long bluetoothdPid(void) {
    NSString *out = capture("/usr/bin/pgrep", (const char *[]){"-x", "bluetoothd"}, 2);
    NSArray *lines = [out componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]];
    for (NSString *line in lines) {
        NSString *trimmed = [line stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
        if (trimmed.length) return strtol([trimmed UTF8String], NULL, 10);
    }
    return 0;
}

static long footprintKiB(long pid) {
    NSString *out = capture("/usr/bin/footprint", (const char *[]){"-pid", [[NSString stringWithFormat:@"%ld", pid] UTF8String]}, 2);
    NSRegularExpression *re = [NSRegularExpression regularExpressionWithPattern:@"Footprint:\\s*([0-9.]+)\\s*([A-Za-z]+)" options:0 error:NULL];
    NSTextCheckingResult *m = [re firstMatchInString:out options:0 range:NSMakeRange(0, out.length)];
    if (!m || m.numberOfRanges < 3) return 0;
    double value = [out substringWithRange:[m rangeAtIndex:1]].doubleValue;
    NSString *unit = [out substringWithRange:[m rangeAtIndex:2]];
    if ([unit isEqualToString:@"KB"]) return (long)(value + 0.5);
    if ([unit isEqualToString:@"MB"]) return (long)(value * 1024 + 0.5);
    if ([unit isEqualToString:@"GB"]) return (long)(value * 1024 * 1024 + 0.5);
    return 0;
}

static int connectedDevices(void) {
    NSString *out = capture("/usr/sbin/system_profiler", (const char *[]){"SPBluetoothDataType"}, 1);
    BOOL inConnected = NO;
    int count = 0;
    for (NSString *line in [out componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]]) {
        if ([line hasPrefix:@"      Connected:"]) { inConnected = YES; continue; }
        if ([line hasPrefix:@"      Not Connected:"]) { inConnected = NO; continue; }
        if (inConnected && [line hasPrefix:@"          "] && line.length > 10) count++;
    }
    return count;
}

static void checkBluetoothd(long thresholdKiB, int confirmDelay, NSString *logFile) {
    long pid = bluetoothdPid();
    if (!pid || footprintKiB(pid) <= thresholdKiB) return;
    sleep(confirmDelay);
    pid = bluetoothdPid();
    if (!pid || footprintKiB(pid) <= thresholdKiB) return;
    if (connectedDevices() != 0) return;
    long second = footprintKiB(pid);
    NSString *msg = [NSString stringWithFormat:@"bluetoothd footprint %ld KiB > %ld KiB, no devices connected; restarting\n", second, thresholdKiB];
    NSString *entry = [NSString stringWithFormat:@"%@ %s", [NSDate date], [msg UTF8String]];
    NSFileHandle *fh = [NSFileHandle fileHandleForWritingAtPath:logFile];
    if (!fh) {
        [entry writeToFile:logFile atomically:YES encoding:NSUTF8StringEncoding error:NULL];
    } else {
        [fh seekToEndOfFile];
        [fh writeData:[entry dataUsingEncoding:NSUTF8StringEncoding]];
        [fh closeFile];
    }
    runProgram("/usr/bin/killall", (const char *[]){"bluetoothd"}, 1);
}

static BOOL kextEnabled(void) {
    io_registry_entry_t root = IORegistryGetRootEntry(kIOMainPortDefault);
    if (!root) return NO;
    CFTypeRef value = IORegistryEntryCreateCFProperty(root, (__bridge CFStringRef)kWatchdogProperty, kCFAllocatorDefault, 0);
    IOObjectRelease(root);
    if (!value) return NO;
    int32_t number = 0;
    BOOL enabled = CFGetTypeID(value) == CFNumberGetTypeID()
        && CFNumberGetValue((CFNumberRef)value, kCFNumberSInt32Type, &number)
        && number == 1;
    CFRelease(value);
    return enabled;
}

int main(void) {
    int interval = getenv("WATCHDOG_INTERVAL_SECONDS") ? atoi(getenv("WATCHDOG_INTERVAL_SECONDS")) : 30;
    if (interval < 1) interval = 1;
    int missesAfter = getenv("WATCHDOG_BOOTOUT_AFTER_MISSES") ? atoi(getenv("WATCHDOG_BOOTOUT_AFTER_MISSES")) : 3;
    if (missesAfter < 1) missesAfter = 1;
    long threshold = getenv("WATCHDOG_THRESHOLD_KIB") ? atol(getenv("WATCHDOG_THRESHOLD_KIB")) : 51200;
    if (threshold < 1) threshold = 51200;
    int confirm = getenv("WATCHDOG_CONFIRM_DELAY") ? atoi(getenv("WATCHDOG_CONFIRM_DELAY")) : 30;
    if (confirm < 0) confirm = 0;
    NSString *logFile = [NSString stringWithUTF8String:getenv("WATCHDOG_LOG_FILE") ?: "/var/log/bluetoothd-watchdog.log"];
    int misses = 0;
    for (;;) {
        if (kextEnabled()) {
            misses = 0;
            checkBluetoothd(threshold, confirm, logFile);
        } else if (++misses >= missesAfter) {
            bootoutSelf();
            break;
        }
        sleep(interval);
    }
    return 0;
}
