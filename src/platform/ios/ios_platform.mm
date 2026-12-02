#include "ios_platform.h"

#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>

#include <SDL3/SDL.h>

#include <cstring>
#include <string>

static id s_audioInterruptionObserver = nil;

static void EnsureDir(NSString *path) {
    [[NSFileManager defaultManager] createDirectoryAtPath:path
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
}

static NSString *DocumentsNSString(void) {
    NSArray<NSString *> *paths =
        NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
    return paths.count > 0 ? paths[0] : NSTemporaryDirectory();
}

static int CopyNSString(NSString *s, char *out, size_t cap) {
    if (!s || !out || cap == 0)
        return 0;
    const char *utf8 = [s UTF8String];
    if (!utf8)
        return 0;
    size_t len = std::strlen(utf8);
    if (len + 1 > cap)
        return 0;
    std::memcpy(out, utf8, len + 1);
    return 1;
}

extern "C" int iOS_GetDocumentsDir(char *out, size_t cap) {
    @autoreleasepool {
        NSString *dir = DocumentsNSString();
        EnsureDir(dir);
        return CopyNSString(dir, out, cap);
    }
}

extern "C" int iOS_GetGameDataDir(char *out, size_t cap) {
    @autoreleasepool {
        NSString *dir = [DocumentsNSString() stringByAppendingPathComponent:@"GameData"];
        EnsureDir(dir);
        return CopyNSString(dir, out, cap);
    }
}

extern "C" int iOS_GetSavesDir(char *out, size_t cap) {
    @autoreleasepool {
        NSString *dir = [DocumentsNSString() stringByAppendingPathComponent:@"Saves"];
        EnsureDir(dir);
        return CopyNSString(dir, out, cap);
    }
}

extern "C" void iOS_ReactivateAudioSession(void) {
    @autoreleasepool {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        NSError *err = nil;
        [session setCategory:AVAudioSessionCategoryAmbient error:&err];
        [session setActive:YES error:&err];
    }
}

extern "C" void iOS_InitPlatform(void) {
    @autoreleasepool {
        SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
        SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "0");

        /* Ensure GameData/ and Saves/ exist so the user sees them in the Files app right away */
        char tmp[1024];
        iOS_GetGameDataDir(tmp, sizeof(tmp));
        iOS_GetSavesDir(tmp, sizeof(tmp));

        iOS_ReactivateAudioSession();

        if (!s_audioInterruptionObserver) {
            s_audioInterruptionObserver = [[NSNotificationCenter defaultCenter]
                addObserverForName:AVAudioSessionInterruptionNotification
                            object:[AVAudioSession sharedInstance]
                             queue:[NSOperationQueue mainQueue]
                        usingBlock:^(NSNotification *note) {
                            NSNumber *typeVal = note.userInfo[AVAudioSessionInterruptionTypeKey];
                            if (typeVal &&
                                [typeVal unsignedIntegerValue] == AVAudioSessionInterruptionTypeEnded) {
                                iOS_ReactivateAudioSession();
                            }
                        }];
        }
    }
}

extern "C" void iOS_GetScreenPixels(int *outWidth, int *outHeight) {
    @autoreleasepool {
        UIScreen *screen = [UIScreen mainScreen];
        CGRect bounds = screen.nativeBounds;
        int w = (int)bounds.size.width;
        int h = (int)bounds.size.height;
        if (w < h) {
            int t = w;
            w = h;
            h = t;
        }
        if (w <= 0 || h <= 0) {
            w = 1920;
            h = 1080;
        }
        if (outWidth)
            *outWidth = w;
        if (outHeight)
            *outHeight = h;
    }
}

static UIWindow *FindActiveKeyWindow(void) {
    for (UIScene *scene in [UIApplication sharedApplication].connectedScenes) {
        if (scene.activationState != UISceneActivationStateForegroundActive &&
            scene.activationState != UISceneActivationStateForegroundInactive)
            continue;
        if ([scene isKindOfClass:[UIWindowScene class]]) {
            UIWindowScene *ws = (UIWindowScene *)scene;
            for (UIWindow *w in ws.windows) {
                if (w.isKeyWindow)
                    return w;
            }
            if (ws.windows.count > 0)
                return ws.windows[0];
        }
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    for (UIWindow *w in [UIApplication sharedApplication].windows) {
        if (w.isKeyWindow)
            return w;
    }
    if ([UIApplication sharedApplication].windows.count > 0)
        return [UIApplication sharedApplication].windows[0];
#pragma clang diagnostic pop
    return nil;
}

extern "C" void iOS_GetSafeInsets(float *left, float *right, float *top, float *bottom) {
    float l = 0.0f, r = 0.0f, t = 0.0f, b = 0.0f;
    @autoreleasepool {
        UIWindow *win = FindActiveKeyWindow();
        if (win && win.bounds.size.width > 0 && win.bounds.size.height > 0) {
            UIEdgeInsets ins = win.safeAreaInsets;
            l = (float)(ins.left / win.bounds.size.width);
            r = (float)(ins.right / win.bounds.size.width);
            t = (float)(ins.top / win.bounds.size.height);
            b = (float)(ins.bottom / win.bounds.size.height);
        }
    }
    if (left) *left = l;
    if (right) *right = r;
    if (top) *top = t;
    if (bottom) *bottom = b;
}

extern "C" int iOS_ScanDocumentsForSource(char *out, size_t cap) {
    @autoreleasepool {
        NSString *docs = DocumentsNSString();
        NSFileManager *fm = [NSFileManager defaultManager];
        NSArray<NSString *> *items = [fm contentsOfDirectoryAtPath:docs error:nil];
        if (!items)
            return 0;

        /* Preferred extensions in priority order */
        NSArray<NSString *> *exts = @[ @"mdf", @"iso", @"bin", @"zip", @"cue", @"mds", @"exe" ];
        for (NSString *wantExt in exts) {
            for (NSString *name in items) {
                if ([name hasPrefix:@"."])
                    continue;
                if ([name isEqualToString:@"GameData"] || [name isEqualToString:@"Saves"])
                    continue;
                NSString *full = [docs stringByAppendingPathComponent:name];
                BOOL isDir = NO;
                if ([fm fileExistsAtPath:full isDirectory:&isDir] && !isDir) {
                    if ([[name.pathExtension lowercaseString] isEqualToString:wantExt]) {
                        return CopyNSString(full, out, cap);
                    }
                }
            }
        }

        /* Also check for a dropped installed game folder containing Levels/ */
        for (NSString *name in items) {
            if ([name hasPrefix:@"."] || [name isEqualToString:@"GameData"] || [name isEqualToString:@"Saves"])
                continue;
            NSString *full = [docs stringByAppendingPathComponent:name];
            BOOL isDir = NO;
            if ([fm fileExistsAtPath:full isDirectory:&isDir] && isDir) {
                NSArray<NSString *> *sub = [fm contentsOfDirectoryAtPath:full error:nil];
                for (NSString *s in sub) {
                    if ([[s lowercaseString] isEqualToString:@"levels"]) {
                        return CopyNSString(full, out, cap);
                    }
                }
            }
        }
        return 0;
    }
}

extern "C" int iOS_IsInsideDocuments(const char *path) {
    if (!path || !*path)
        return 0;
    @autoreleasepool {
        NSString *docs = [DocumentsNSString() stringByStandardizingPath];
        NSString *p = [[NSString stringWithUTF8String:path] stringByStandardizingPath];
        if (![p hasPrefix:docs])
            return 0;
        /* Don't allow deleting GameData or Saves themselves */
        NSString *gd = [docs stringByAppendingPathComponent:@"GameData"];
        NSString *sv = [docs stringByAppendingPathComponent:@"Saves"];
        if ([p hasPrefix:gd] || [p hasPrefix:sv])
            return 0;
        return 1;
    }
}
