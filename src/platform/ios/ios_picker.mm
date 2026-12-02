#include "ios_picker.h"

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

@interface SdwDocumentPickerDelegate : NSObject <UIDocumentPickerDelegate>
@property (nonatomic, assign) iOS_PickerCallback callback;
@property (nonatomic, assign) void *userdata;
@property (nonatomic, strong) NSURL *scopedUrl;
@end

static SdwDocumentPickerDelegate *s_activeDelegate = nil;

@implementation SdwDocumentPickerDelegate

- (void)releaseScope {
    if (self.scopedUrl) {
        [self.scopedUrl stopAccessingSecurityScopedResource];
        self.scopedUrl = nil;
    }
}

- (void)documentPicker:(UIDocumentPickerViewController *)controller
    didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
    (void)controller;
    NSURL *url = urls.count > 0 ? urls[0] : nil;
    if (!url) {
        if (self.callback)
            self.callback(nullptr, self.userdata);
        return;
    }
    if ([url startAccessingSecurityScopedResource]) {
        self.scopedUrl = url;
    }
    const char *path = [url.path UTF8String];
    if (self.callback)
        self.callback(path, self.userdata);
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)controller {
    (void)controller;
    if (self.callback)
        self.callback(nullptr, self.userdata);
}

@end

static UIViewController *FindTopViewController(void) {
    UIWindow *keyWin = nil;
    for (UIScene *scene in [UIApplication sharedApplication].connectedScenes) {
        if ([scene isKindOfClass:[UIWindowScene class]]) {
            UIWindowScene *ws = (UIWindowScene *)scene;
            for (UIWindow *w in ws.windows) {
                if (w.isKeyWindow && w.rootViewController) {
                    keyWin = w;
                    break;
                }
            }
            if (!keyWin) {
                for (UIWindow *w in ws.windows) {
                    if (w.rootViewController) {
                        keyWin = w;
                        break;
                    }
                }
            }
        }
        if (keyWin)
            break;
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (!keyWin) {
        for (UIWindow *w in [UIApplication sharedApplication].windows) {
            if (w.isKeyWindow && w.rootViewController) {
                keyWin = w;
                break;
            }
        }
        if (!keyWin && [UIApplication sharedApplication].windows.count > 0)
            keyWin = [UIApplication sharedApplication].windows[0];
    }
#pragma clang diagnostic pop
    UIViewController *vc = keyWin.rootViewController;
    while (vc.presentedViewController)
        vc = vc.presentedViewController;
    return vc;
}

extern "C" void iOS_ReleasePickedSource(void) {
    @autoreleasepool {
        if (s_activeDelegate) {
            [s_activeDelegate releaseScope];
        }
    }
}

extern "C" void iOS_PickGameSource(int pickFolder, iOS_PickerCallback cb, void *userdata) {
    dispatch_async(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            iOS_ReleasePickedSource();

            UIViewController *presenter = FindTopViewController();
            if (!presenter) {
                if (cb)
                    cb(nullptr, userdata);
                return;
            }

            NSArray<UTType *> *types = nil;
            if (pickFolder) {
                types = @[ UTTypeFolder ];
            } else {
                /* UTTypeItem allows picking .zip, .mdf, .mds, .iso, .bin, .cue, .exe from Files/iCloud */
                types = @[ UTTypeItem ];
            }

            UIDocumentPickerViewController *picker =
                [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types asCopy:NO];
            picker.allowsMultipleSelection = NO;
            picker.modalPresentationStyle = UIModalPresentationFormSheet;
            if (picker.popoverPresentationController) {
                picker.popoverPresentationController.sourceView = presenter.view;
                picker.popoverPresentationController.sourceRect =
                    CGRectMake(CGRectGetMidX(presenter.view.bounds), CGRectGetMidY(presenter.view.bounds), 1, 1);
            }

            s_activeDelegate = [[SdwDocumentPickerDelegate alloc] init];
            s_activeDelegate.callback = cb;
            s_activeDelegate.userdata = userdata;
            picker.delegate = s_activeDelegate;

            [presenter presentViewController:picker animated:YES completion:nil];
        }
    });
}
