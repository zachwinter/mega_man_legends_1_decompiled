/* iOS runtime bridge (ios_runtime.h, issue #26): container home fallback and AVAudioSession lifecycle.
 * Compiled on Apple platforms; on macOS/desktop it is an inert translation unit. */
#include <TargetConditionals.h>

#if defined(PC_IOS) && TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>

#include "ios_runtime.h"

#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int runtime_ready;
static int session_started;
static int session_active;
static unsigned long long generation;
static void *event_handler;
static void *event_user;
static id observer;

static void set_err(const char *what, NSError *err) {
    fprintf(stderr, "pc_game: ios audio: %s: %s\n", what,
            err != nil && [err localizedDescription] != nil ? [[err localizedDescription] UTF8String] : "unknown error");
}

static int apply_category(AVAudioSession *session, NSError **err) {
    /* Playback ignores the silent switch and plays while the screen is locked if the app is allowed to run;
     * the app does not declare background audio, so iOS suspends it in the background. No MixWithOthers: the
     * game owns the audio session while it is active. */
    return [session setCategory:AVAudioSessionCategoryPlayback mode:AVAudioSessionModeDefault options:0 error:err] ? 0 : -1;
}

static void emit_event(PcIosAudioEvent event, int detail, unsigned long long gen) {
    PcIosAudioEventHandler handler;

    if (__atomic_load_n(&generation, __ATOMIC_ACQUIRE) != gen) {
        return;
    }
    handler = (PcIosAudioEventHandler)__atomic_load_n(&event_handler, __ATOMIC_ACQUIRE);
    if (handler != NULL) {
        handler(event, detail, __atomic_load_n(&event_user, __ATOMIC_ACQUIRE));
    }
}

static void dispatch_event(PcIosAudioEvent event, int detail) {
    unsigned long long gen = __atomic_load_n(&generation, __ATOMIC_ACQUIRE);

    if ([NSThread isMainThread]) {
        emit_event(event, detail, gen);
    } else {
        dispatch_async(dispatch_get_main_queue(), ^{
            emit_event(event, detail, gen);
        });
    }
}

/* Called synchronously on the notification's posting thread, before SDL CoreAudio's own listener (we register
 * before SDL opens the device), so the session is active before SDL tries to restart its AudioQueue. */
@interface PcIosAudioObserver : NSObject
@end

@implementation PcIosAudioObserver
- (void)interruption:(NSNotification *)note {
    NSNumber *type = note.userInfo[AVAudioSessionInterruptionTypeKey];
    NSUInteger value = type != nil ? type.unsignedIntegerValue : AVAudioSessionInterruptionTypeBegan;

    if (value == AVAudioSessionInterruptionTypeBegan) {
        dispatch_event(PC_IOS_AUDIO_EVENT_INTERRUPTION_BEGAN, 0);
    } else {
        NSNumber *options = note.userInfo[AVAudioSessionInterruptionOptionKey];
        int should_resume = options != nil && (options.unsignedIntegerValue & AVAudioSessionInterruptionOptionShouldResume) != 0;
        NSError *err = nil;

        if (session_started) {
            AVAudioSession *session = [AVAudioSession sharedInstance];
            if (apply_category(session, &err) != 0) {
                set_err("category after interruption", err);
            }
            err = nil;
            if (![session setActive:YES error:&err]) {
                NSError *again = nil;
                /* A just-ended interruption may still be releasing the session; one retry. */
                if (![session setActive:YES error:&again]) {
                    set_err("activate after interruption", again != nil ? again : err);
                } else {
                    session_active = 1;
                }
            } else {
                session_active = 1;
            }
        }
        dispatch_event(PC_IOS_AUDIO_EVENT_INTERRUPTION_ENDED, should_resume);
    }
}

- (void)routeChanged:(NSNotification *)note {
    NSNumber *reason = note.userInfo[AVAudioSessionRouteChangeReasonKey];
    dispatch_event(PC_IOS_AUDIO_EVENT_ROUTE_CHANGED, reason != nil ? (int)reason.unsignedIntegerValue : 0);
}

- (void)mediaServicesReset:(NSNotification *)note {
    (void)note;
    session_active = 0;
    dispatch_event(PC_IOS_AUDIO_EVENT_MEDIA_SERVICES_RESET, 0);
}

- (void)becameActive:(NSNotification *)note {
    (void)note;
    if (session_started && !session_active) {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        NSError *err = nil;

        (void)apply_category(session, &err);
        err = nil;
        if ([session setActive:YES error:&err]) {
            session_active = 1;
        }
    }
}
@end

int pc_ios_runtime_init(void) {
    if (!runtime_ready) {
        runtime_ready = 1;
    }
    return 0;
}

int pc_ios_runtime_home(char *out, size_t size) {
    const char *home = getenv("HOME");

    if (home != NULL && home[0] == '/' && strlen(home) < size) {
        snprintf(out, size, "%s", home);
        return 0;
    }
    @autoreleasepool {
        NSString *path = NSHomeDirectory();
        const char *utf8 = path != nil ? [path fileSystemRepresentation] : NULL;

        if (utf8 != NULL && utf8[0] == '/' && strlen(utf8) < size) {
            snprintf(out, size, "%s", utf8);
            return 0;
        }
    }
    return -1;
}

void pc_ios_audio_session_set_handler(PcIosAudioEventHandler handler, void *user) {
    __atomic_store_n(&event_user, user, __ATOMIC_RELEASE);
    __atomic_store_n(&event_handler, (void *)handler, __ATOMIC_RELEASE);
}

int pc_ios_audio_session_start(void) {
    @autoreleasepool {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        NSError *err = nil;

        if (session_started) {
            return 0;
        }
        if (apply_category(session, &err) != 0) {
            set_err("set category", err);
            return -1;
        }
        if (observer == nil) {
            PcIosAudioObserver *o = [[PcIosAudioObserver alloc] init];
            NSNotificationCenter *center = [NSNotificationCenter defaultCenter];

            [center addObserver:o selector:@selector(interruption:) name:AVAudioSessionInterruptionNotification object:nil];
            [center addObserver:o selector:@selector(routeChanged:) name:AVAudioSessionRouteChangeNotification object:nil];
            [center addObserver:o selector:@selector(mediaServicesReset:) name:AVAudioSessionMediaServicesWereResetNotification object:nil];
            [center addObserver:o selector:@selector(becameActive:) name:UIApplicationDidBecomeActiveNotification object:nil];
            observer = o;
        }
        __atomic_add_fetch(&generation, 1u, __ATOMIC_ACQ_REL);
        session_started = 1;
        session_active = 0;
        fprintf(stderr, "pc_game: ios audio: AVAudioSession category=%s mode=%s (playback; interruption/route observers installed)\n",
                [[session category] UTF8String], [[session mode] UTF8String]);
        return 0;
    }
}

void pc_ios_audio_session_stop(void) {
    @autoreleasepool {
        if (observer != nil) {
            [[NSNotificationCenter defaultCenter] removeObserver:observer];
            [observer release];
            observer = nil;
        }
        __atomic_add_fetch(&generation, 1u, __ATOMIC_ACQ_REL);
        if (session_started && session_active) {
            NSError *err = nil;
            if (![[AVAudioSession sharedInstance] setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:&err]) {
                set_err("deactivate", err);
            }
        }
        session_started = 0;
        session_active = 0;
    }
}

int pc_ios_audio_session_set_active(int active) {
    @autoreleasepool {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        NSError *err = nil;

        if (!session_started) {
            return -1;
        }
        if (active) {
            if (apply_category(session, &err) != 0) {
                set_err("set category", err);
                return -1;
            }
            if (!session_active) {
                if (![session setActive:YES error:&err]) {
                    set_err("activate", err);
                    return -1;
                }
                session_active = 1;
            }
            return 0;
        }
        if (session_active) {
            if (![session setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:&err]) {
                set_err("deactivate", err);
                return -1;
            }
            session_active = 0;
        }
        return 0;
    }
}

int pc_ios_audio_session_reconfigure(void) {
    @autoreleasepool {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        NSError *err = nil;

        if (!session_started) {
            return -1;
        }
        session_active = 0;
        if (apply_category(session, &err) != 0) {
            set_err("set category after media reset", err);
            return -1;
        }
        if (![session setActive:YES error:&err]) {
            set_err("activate after media reset", err);
            return -1;
        }
        session_active = 1;
        return 0;
    }
}

const char *pc_ios_audio_session_category(void) {
    static char category[64];

    @autoreleasepool {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        const char *text = [[session category] UTF8String];

        snprintf(category, sizeof(category), "%s", text != NULL ? text : "");
    }
    return category;
}

#else

/* Desktop Apple builds compile this file through the shared metal source list; keep an inert declaration. */
typedef int pc_ios_runtime_desktop_unused;

#endif
