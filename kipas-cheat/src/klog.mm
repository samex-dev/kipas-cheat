// language: ObjC++, file: klog.mm, target: iOS 15+
// Append-only breadcrumb log. No NSLog: a signed-free re-signed app still writes Documents,
// and Documents is reachable from the Files app, which is the only debugger this device has.
#import <Foundation/Foundation.h>

#include <stdarg.h>
#include <stdio.h>

#include "klog.hpp"

// 96 KB was deleting the file mid-session and destroying exactly the early lines we needed.
// Rotate instead of losing them, and give the session room to breathe.
static const unsigned long long kMaxLogBytes = 1024 * 1024;

static NSString* kipas_log_path(void) {
    NSArray<NSString*>* dirs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
    NSString* base = dirs.count ? dirs[0] : NSTemporaryDirectory();
    return [base stringByAppendingPathComponent:@"kipas_cheat.log"];
}

extern "C" void kipas_log(const char* fmt, ...) {
    char buf[900];
    buf[0] = '\0';
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    @autoreleasepool {
        NSFileManager* fm = [NSFileManager defaultManager];
        NSString* path = kipas_log_path();

        // Rotate, never delete: kipas_cheat.log.old keeps the previous session.
        NSDictionary* attrs = [fm attributesOfItemAtPath:path error:nil];
        if (attrs && [attrs[NSFileSize] unsignedLongLongValue] > kMaxLogBytes) {
            NSString* old = [path stringByAppendingString:@".old"];
            [fm removeItemAtPath:old error:nil];
            [fm moveItemAtPath:path toPath:old error:nil];
        }
        if (![fm fileExistsAtPath:path]) {
            [fm createFileAtPath:path contents:nil attributes:nil];
        }

        NSDate* now = [NSDate date];
        NSString* line = [NSString stringWithFormat:@"[%llu] %s\n",
                                                    (unsigned long long)([now timeIntervalSince1970] * 1000.0),
                                                    buf];
        NSData* data = [line dataUsingEncoding:NSUTF8StringEncoding];
        NSFileHandle* fh = [NSFileHandle fileHandleForWritingAtPath:path];
        if (!fh) return;
        @try {
            [fh seekToEndOfFile];
            [fh writeData:data];
            [fh closeFile];
        } @catch (__unused NSException* e) {
        }
    }
}
