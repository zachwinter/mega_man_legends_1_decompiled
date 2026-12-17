/* iOS runtime bridge (ios_runtime.h, issue #26): container home fallback and AVAudioSession lifecycle.
 * Compiled on Apple platforms; on macOS/desktop it is an inert translation unit. */
#include <TargetConditionals.h>

#if defined(PC_IOS) && TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>
#import <CoreMotion/CoreMotion.h>
#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <SDL3/SDL.h>

#include "ios_runtime.h"
#include "pad_sdl.h"
extern "C" {
#include "pc_log.h"
}
#include "touch_pad.h"
#include "../game/user_import.h"
#include "../game/user_paths.h"
#include "../game/settings_registry.h"

#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>


/* ---- always-on iOS diagnostic log tee (stdout/stderr -> console + file) ------------------------------------ */

static int tee_started;
static int tee_pipe_read = -1;
static int tee_log_fd = -1;
static int tee_saved_out = -1;
static int tee_saved_err = -1;
static pthread_t tee_thread;
static char tee_log_path[PATH_MAX];

static void tee_write_all(int fd, const char *buf, size_t len) {
    while (len > 0) {
        ssize_t n = write(fd, buf, len);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        buf += n;
        len -= (size_t)n;
    }
}

static void *tee_reader(void *arg) {
    char buf[4096];
    ssize_t n;

    (void)arg;
    while ((n = read(tee_pipe_read, buf, sizeof(buf))) != 0) {
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (tee_saved_out >= 0) tee_write_all(tee_saved_out, buf, (size_t)n);
        if (tee_saved_err >= 0) tee_write_all(tee_saved_err, buf, (size_t)n);
        if (tee_log_fd >= 0) tee_write_all(tee_log_fd, buf, (size_t)n);
    }
    return NULL;
}

static void tee_drain(void) {
    if (!tee_started) return;
    fflush(stdout);
    fflush(stderr);
    close(STDOUT_FILENO);
    close(STDERR_FILENO);
    (void)pthread_join(tee_thread, NULL);
    if (tee_pipe_read >= 0) close(tee_pipe_read);
    if (tee_log_fd >= 0) close(tee_log_fd);
    if (tee_saved_out >= 0) close(tee_saved_out);
    if (tee_saved_err >= 0) close(tee_saved_err);
    tee_pipe_read = tee_log_fd = tee_saved_out = tee_saved_err = -1;
    tee_started = 0;
}

int pc_ios_log_tee_start(const char *log_dir) {
    const char *disable = getenv("MML_IOS_LOG");
    char dir[PATH_MAX], logs[PATH_MAX], latest[PATH_MAX], prev[PATH_MAX];
    int pipefd[2];

    if (tee_started) return 0;
    if (disable != NULL && strcmp(disable, "0") == 0) return 0;
    if (log_dir == NULL || log_dir[0] == 0 || strlen(log_dir) > sizeof(dir) - 32) return -1;
    snprintf(dir, sizeof(dir), "%s", log_dir);
    snprintf(logs, sizeof(logs), "%s/logs", dir);
    (void)mkdir(dir, 0755);
    (void)mkdir(logs, 0755);
    snprintf(latest, sizeof(latest), "%s/ios-last.log", logs);
    snprintf(prev, sizeof(prev), "%s/ios-prev.log", logs);
    (void)rename(latest, prev);
    tee_log_fd = open(latest, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    if (tee_log_fd < 0) return -1;
    snprintf(tee_log_path, sizeof(tee_log_path), "%s", latest);
    if (pipe(pipefd) != 0) {
        close(tee_log_fd);
        tee_log_fd = -1;
        return -1;
    }
    tee_saved_out = dup(STDOUT_FILENO);
    tee_saved_err = dup(STDERR_FILENO);
    if (tee_saved_out < 0 || tee_saved_err < 0) {
        close(pipefd[0]); close(pipefd[1]);
        if (tee_saved_out >= 0) close(tee_saved_out);
        if (tee_saved_err >= 0) close(tee_saved_err);
        close(tee_log_fd);
        tee_saved_out = tee_saved_err = tee_log_fd = -1;
        return -1;
    }
    fflush(NULL);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    tee_pipe_read = pipefd[0];
    if (dup2(pipefd[1], STDOUT_FILENO) < 0 || dup2(pipefd[1], STDERR_FILENO) < 0) {
        close(pipefd[1]); close(pipefd[0]);
        tee_saved_out = tee_saved_err = tee_log_fd = -1;
        return -1;
    }
    close(pipefd[1]);
    if (pthread_create(&tee_thread, NULL, tee_reader, NULL) != 0) {
        close(tee_pipe_read);
        tee_pipe_read = -1;
        tee_saved_out = tee_saved_err = tee_log_fd = -1;
        return -1;
    }
    tee_started = 1;
    atexit(tee_drain);
    return 0;
}

const char *pc_ios_log_tee_path(void) {
    return tee_started ? tee_log_path : NULL;
}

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

/* ---- Native CoreMotion bridge (issue #33) ---- */

static CMMotionManager *motion_manager;
#if !TARGET_OS_SIMULATOR
static NSOperationQueue *motion_queue;
#endif
static pthread_mutex_t motion_lock = PTHREAD_MUTEX_INITIALIZER;
static PcMotionSample motion_latest;
static int motion_has_sample;
static int motion_configured;
static int motion_started;
static int motion_sensor_active;
static int motion_available;
#if !TARGET_OS_SIMULATOR
static int motion_error_logged;
#endif
static int motion_recenter_requested;
static char motion_reason[128] = "not started";

static int pc_ios_interface_orientation(void) {
    int orientation = PC_MOTION_ORIENTATION_LANDSCAPE_LEFT;

    if ([NSThread isMainThread]) {
        @autoreleasepool {
            for (UIScene *scene in [UIApplication sharedApplication].connectedScenes) {
                if (![scene isKindOfClass:[UIWindowScene class]]) continue;
                UIWindowScene *window_scene = (UIWindowScene *)scene;
                switch (window_scene.interfaceOrientation) {
                case UIInterfaceOrientationLandscapeLeft:
                    orientation = PC_MOTION_ORIENTATION_LANDSCAPE_LEFT;
                    break;
                case UIInterfaceOrientationLandscapeRight:
                    orientation = PC_MOTION_ORIENTATION_LANDSCAPE_RIGHT;
                    break;
                case UIInterfaceOrientationPortrait:
                    orientation = PC_MOTION_ORIENTATION_PORTRAIT;
                    break;
                case UIInterfaceOrientationPortraitUpsideDown:
                    orientation = PC_MOTION_ORIENTATION_PORTRAIT_UPSIDE_DOWN;
                    break;
                default:
                    break;
                }
                break;
            }
        }
    }
    return orientation;
}

static void motion_set_reason(const char *reason) {
    snprintf(motion_reason, sizeof(motion_reason), "%s", reason != NULL ? reason : "");
}

static void motion_clear_sample(void) {
    pthread_mutex_lock(&motion_lock);
    memset(&motion_latest, 0, sizeof(motion_latest));
    motion_has_sample = 0;
    pthread_mutex_unlock(&motion_lock);
}

static int motion_start_sensor(void) {
    @autoreleasepool {
        if (motion_started && motion_sensor_active) {
            return 0;
        }
        if (!motion_configured) {
            motion_set_reason("motion is disabled");
            return -1;
        }
#if TARGET_OS_SIMULATOR
        motion_available = 0;
        motion_set_reason("iOS Simulator has no motion sensors");
        fprintf(stderr, "pc_game: ios motion: sensor=unavailable reason=%s\n", motion_reason);
        return -1;
#else
        if (motion_manager == nil) {
            motion_manager = [[CMMotionManager alloc] init];
        }
        if (![motion_manager isDeviceMotionAvailable]) {
            motion_available = 0;
            motion_set_reason("device motion is not available on this device");
            fprintf(stderr, "pc_game: ios motion: sensor=unavailable reason=%s\n", motion_reason);
            return -1;
        }
        if (motion_queue == nil) {
            motion_queue = [[NSOperationQueue alloc] init];
            motion_queue.name = @"pc_motion";
            motion_queue.maxConcurrentOperationCount = 1;
        }
        motion_clear_sample();
        motion_error_logged = 0;
        motion_manager.deviceMotionUpdateInterval = 1.0 / 60.0;
        {
            CMAttitudeReferenceFrame frames = [CMMotionManager availableAttitudeReferenceFrames];
            CMDeviceMotionHandler handler = ^(CMDeviceMotion *motion, NSError *error) {
                if (error != nil || motion == nil) {
                    if (!motion_error_logged) {
                        motion_error_logged = 1;
                        fprintf(stderr, "pc_game: ios motion: update error: %s\n",
                                error != nil && [error localizedDescription] != nil
                                    ? [[error localizedDescription] UTF8String] : "no motion data");
                    }
                    return;
                }
                pthread_mutex_lock(&motion_lock);
                motion_latest.gravity_x = (float)motion.gravity.x;
                motion_latest.gravity_y = (float)motion.gravity.y;
                motion_latest.gravity_z = (float)motion.gravity.z;
                motion_latest.accel_x = (float)motion.userAcceleration.x;
                motion_latest.accel_y = (float)motion.userAcceleration.y;
                motion_latest.accel_z = (float)motion.userAcceleration.z;
                motion_latest.rotation_x = (float)motion.rotationRate.x;
                motion_latest.rotation_y = (float)motion.rotationRate.y;
                motion_latest.rotation_z = (float)motion.rotationRate.z;
                motion_latest.orientation = PC_MOTION_ORIENTATION_LANDSCAPE_LEFT;
                motion_latest.valid = 1;
                motion_has_sample = 1;
                pthread_mutex_unlock(&motion_lock);
            };
            if ((frames & CMAttitudeReferenceFrameXArbitraryZVertical) != 0) {
                [motion_manager startDeviceMotionUpdatesUsingReferenceFrame:CMAttitudeReferenceFrameXArbitraryZVertical
                                                                    toQueue:motion_queue
                                                                withHandler:handler];
            } else {
                [motion_manager startDeviceMotionUpdatesToQueue:motion_queue withHandler:handler];
            }
        }
        if (![motion_manager isDeviceMotionActive]) {
            motion_available = 0;
            motion_set_reason("CoreMotion did not start device motion updates");
            fprintf(stderr, "pc_game: ios motion: sensor=unavailable reason=%s\n", motion_reason);
            return -1;
        }
        motion_available = 1;
        motion_started = 1;
        motion_sensor_active = 1;
        motion_set_reason("active");
        fprintf(stderr, "pc_game: ios motion: sensor=available interval_ms=16 queue=pc_motion\n");
        return 0;
#endif
    }
}

static void motion_stop_sensor(void) {
    @autoreleasepool {
        if (motion_manager != nil && [motion_manager isDeviceMotionActive]) {
            [motion_manager stopDeviceMotionUpdates];
        }
        motion_sensor_active = 0;
        motion_clear_sample();
        if (motion_configured) {
            motion_set_reason("paused");
        } else {
            motion_set_reason("stopped");
        }
    }
}

int pc_ios_motion_start(const PcMotionConfig *config) {
    motion_configured = config != NULL && config->enabled;
    if (!motion_configured) {
        motion_stop_sensor();
        motion_set_reason("motion is disabled");
        return -1;
    }
    return motion_start_sensor();
}

void pc_ios_motion_set_config(const PcMotionConfig *config) {
    int was_configured = motion_configured;

    motion_configured = config != NULL && config->enabled;
    if (!motion_configured) {
        if (motion_sensor_active) motion_stop_sensor();
        motion_set_reason("motion is disabled");
    } else if (motion_sensor_active) {
        motion_set_reason("active");
    } else if (!was_configured) {
        motion_set_reason("configured; starts on resume");
    }
}

void pc_ios_motion_stop(void) {
    motion_configured = 0;
    motion_stop_sensor();
    motion_available = 0;
    motion_set_reason("stopped");
}

void pc_ios_motion_set_active(int active) {
    if (!motion_configured) {
        return;
    }
    if (active) {
        if (!motion_sensor_active) {
            (void)motion_start_sensor();
        }
    } else if (motion_sensor_active) {
        @autoreleasepool {
            if (motion_manager != nil && [motion_manager isDeviceMotionActive]) {
                [motion_manager stopDeviceMotionUpdates];
            }
        }
        motion_sensor_active = 0;
        motion_clear_sample();
        motion_set_reason("paused");
        fprintf(stderr, "pc_game: ios motion: active=0 reason=pause\n");
    }
}

int pc_ios_motion_latest(PcMotionSample *out) {
    int have;
    PcMotionSample sample;

    if (out == NULL) {
        return 0;
    }
    pthread_mutex_lock(&motion_lock);
    have = motion_has_sample;
    sample = motion_latest;
    pthread_mutex_unlock(&motion_lock);
    if (!have) {
        memset(out, 0, sizeof(*out));
        return 0;
    }
    sample.orientation = pc_ios_interface_orientation();
    sample.valid = 1;
    *out = sample;
    return 1;
}

void pc_ios_motion_recenter(void) {
    __atomic_store_n(&motion_recenter_requested, 1, __ATOMIC_RELEASE);
}

int pc_ios_motion_take_recenter(void) {
    return __atomic_exchange_n(&motion_recenter_requested, 0, __ATOMIC_ACQ_REL) != 0;
}

int pc_ios_motion_available(void) {
    return motion_available;
}

const char *pc_ios_motion_status_reason(void) {
    return motion_reason;
}

/* ---- Disc image import and first-run onboarding (issue #27) ---- */

/* Keep the player's config/docs paths for the in-game replace menu (set by pc_ios_first_run). */
static char ios_config_path[PC_IMPORT_PATH_MAX];
static char ios_documents_path[PC_IMPORT_PATH_MAX];
static int ios_onboarding_done;
static int ios_onboarding_result;

static UIWindow *pc_key_window(void) {
    for (UIScene *scene in [UIApplication sharedApplication].connectedScenes) {
        if (![scene isKindOfClass:[UIWindowScene class]]) {
            continue;
        }
        UIWindowScene *window_scene = (UIWindowScene *)scene;
        for (UIWindow *window in window_scene.windows) {
            if (window.isKeyWindow) {
                return window;
            }
        }
    }
    for (UIScene *scene in [UIApplication sharedApplication].connectedScenes) {
        if (![scene isKindOfClass:[UIWindowScene class]]) {
            continue;
        }
        UIWindowScene *window_scene = (UIWindowScene *)scene;
        for (UIWindow *window in window_scene.windows) {
            if (!window.hidden) {
                return window;
            }
        }
    }
    return nil;
}

static UIWindowScene *pc_window_scene(void) {
    for (UIScene *scene in [UIApplication sharedApplication].connectedScenes) {
        if ([scene isKindOfClass:[UIWindowScene class]] && scene.activationState != UISceneActivationStateUnattached) {
            return (UIWindowScene *)scene;
        }
    }
    for (UIScene *scene in [UIApplication sharedApplication].connectedScenes) {
        if ([scene isKindOfClass:[UIWindowScene class]]) {
            return (UIWindowScene *)scene;
        }
    }
    return nil;
}

static UIViewController *pc_top_view_controller(UIViewController *base) {
    UIViewController *vc = base;
    while (vc.presentedViewController != nil) {
        vc = vc.presentedViewController;
    }
    return vc;
}

static UIViewController *pc_current_top_view_controller(void) {
    UIWindow *window = pc_key_window();
    if (window == nil || window.rootViewController == nil) {
        return nil;
    }
    return pc_top_view_controller(window.rootViewController);
}

static UILabel *pc_label(NSString *text, UIFont *font, UIColor *color, NSTextAlignment alignment) {
    UILabel *label = [[UILabel alloc] init];
    label.text = text;
    label.font = font;
    label.textColor = color;
    label.textAlignment = alignment;
    label.numberOfLines = 0;
    label.translatesAutoresizingMaskIntoConstraints = NO;
    return label;
}

static UIButton *pc_button(NSString *title, BOOL filled) {
    /* Return +1 ownership like pc_label: some buttons are kept in controller ivars and released in -dealloc
     * (the stack view also retains them). [UIButton buttonWithType:] is autoreleased, so retain it before return. */
    UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
    UIButtonConfiguration *config = filled ? [UIButtonConfiguration filledButtonConfiguration]
                                           : [UIButtonConfiguration plainButtonConfiguration];
    config.title = title;
    config.cornerStyle = UIButtonConfigurationCornerStyleMedium;
    button.configuration = config;
    button.translatesAutoresizingMaskIntoConstraints = NO;
    return [button retain];
}

static void pc_set_button_title(UIButton *button, NSString *title) {
    UIButtonConfiguration *config = button.configuration;
    config.title = title;
    button.configuration = config;
}

@class PcIosImportController;

static void pc_ios_replace_closed(PcIosImportController *controller);


/* The background import job: the controller is retained by the job and released when its completion runs. */
typedef struct PcIosImportJob {
    PcIosImportController *controller;
    PcImportPlan plan;
    char config_path[PC_IMPORT_PATH_MAX];
    char disc[PC_IMPORT_PATH_MAX];
    char error[PC_IMPORT_ERR_MAX];
    uint64_t total;
    int last_percent;
    int rc;
} PcIosImportJob;

@interface PcIosImportController : UIViewController <UIDocumentPickerDelegate>
{
    BOOL replace_mode;
    BOOL importing;
    NSString *config_path;
    NSString *documents_path;
    NSString *initial_error;
    NSString *legacy_cue;
    NSString *legacy_bin;
    NSString *legacy_chd;
    NSArray<NSURL *> *active_urls;
    UILabel *error_label;
    UILabel *status_label;
    UILabel *storage_label;
    UIProgressView *progress_view;
    UIButton *import_button;
    UIButton *legacy_button;
    UIButton *cancel_button;
}
- (instancetype)initWithReplaceMode:(BOOL)replace configPath:(NSString *)configPath documentsPath:(NSString *)documentsPath;
- (void)setInitialError:(NSString *)message;
- (void)setLegacyCue:(NSString *)cue bin:(NSString *)bin chd:(NSString *)chd;
- (void)updateProgressPercent:(int)percent;
- (void)finishImport:(BOOL)ok disc:(NSString *)disc error:(NSString *)message;
@end

static NSString *pc_import_incoming_dir(NSString *config_path) {
    char dir[PC_IMPORT_PATH_MAX];

    if (config_path == nil || pc_import_config_dir(config_path.UTF8String, dir, sizeof(dir)) != 0) {
        return nil;
    }
    return [NSString stringWithFormat:@"%s/import/incoming", dir];
}

static void pc_remove_incoming(NSString *config_path) {
    NSString *incoming = pc_import_incoming_dir(config_path);

    if (incoming != nil) {
        [[NSFileManager defaultManager] removeItemAtPath:incoming error:nil];
    }
}

@implementation PcIosImportController

- (instancetype)initWithReplaceMode:(BOOL)replace configPath:(NSString *)configPath documentsPath:(NSString *)documentsPath {
    self = [super initWithNibName:nil bundle:nil];
    if (self != nil) {
        replace_mode = replace;
        config_path = [configPath copy];
        documents_path = [documentsPath copy];
        self.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
    }
    return self;
}

- (void)dealloc {
    [config_path release];
    [documents_path release];
    [initial_error release];
    [legacy_cue release];
    [legacy_bin release];
    [legacy_chd release];
    [active_urls release];
    [error_label release];
    [status_label release];
    [storage_label release];
    [progress_view release];
    [import_button release];
    [legacy_button release];
    [cancel_button release];
    [super dealloc];
}

- (void)setInitialError:(NSString *)message {
    if (initial_error != message) {
        [initial_error release];
        initial_error = [message copy];
    }
    if (self.isViewLoaded && error_label != nil) {
        [self showError:initial_error];
    }
}

- (void)setLegacyCue:(NSString *)cue bin:(NSString *)bin chd:(NSString *)chd {
    [legacy_cue release];
    [legacy_bin release];
    [legacy_chd release];
    legacy_cue = [cue copy];
    legacy_bin = [bin copy];
    legacy_chd = [chd copy];
    if (self.isViewLoaded && legacy_button != nil) {
        [self updateLegacyButton];
    }
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithRed:0.05 green:0.07 blue:0.13 alpha:1.0];

    UIScrollView *scroll = [[UIScrollView alloc] init];
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    scroll.alwaysBounceVertical = YES;
    [self.view addSubview:scroll];

    UIStackView *stack = [[UIStackView alloc] init];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.alignment = UIStackViewAlignmentFill;
    stack.spacing = 10;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [scroll addSubview:stack];

    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [scroll.topAnchor constraintEqualToAnchor:safe.topAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor],
        [scroll.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor],
        [stack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:10],
        [stack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-10],
        [stack.centerXAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.centerXAnchor],
        [stack.leadingAnchor constraintGreaterThanOrEqualToAnchor:scroll.frameLayoutGuide.leadingAnchor constant:24],
        [stack.trailingAnchor constraintLessThanOrEqualToAnchor:scroll.frameLayoutGuide.trailingAnchor constant:-24],
        [stack.widthAnchor constraintLessThanOrEqualToConstant:560],
    ]];
    NSLayoutConstraint *wide = [stack.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor constant:-48];
    wide.priority = UILayoutPriorityDefaultHigh;
    wide.active = YES;

    UIView *icon_row = [[UIView alloc] init];
    icon_row.translatesAutoresizingMaskIntoConstraints = NO;
    UIView *icon_tile = [[UIView alloc] init];
    icon_tile.translatesAutoresizingMaskIntoConstraints = NO;
    icon_tile.backgroundColor = [UIColor systemBlueColor];
    icon_tile.layer.cornerRadius = 14;
    [icon_row addSubview:icon_tile];
    UIImage *icon_image = [UIImage systemImageNamed:@"opticaldisc.fill"];
    if (icon_image != nil) {
        UIImageView *icon_view = [[UIImageView alloc] initWithImage:icon_image];
        icon_view.translatesAutoresizingMaskIntoConstraints = NO;
        icon_view.tintColor = [UIColor whiteColor];
        icon_view.contentMode = UIViewContentModeScaleAspectFit;
        [icon_tile addSubview:icon_view];
        [NSLayoutConstraint activateConstraints:@[
            [icon_view.centerXAnchor constraintEqualToAnchor:icon_tile.centerXAnchor],
            [icon_view.centerYAnchor constraintEqualToAnchor:icon_tile.centerYAnchor],
            [icon_view.widthAnchor constraintEqualToConstant:32],
            [icon_view.heightAnchor constraintEqualToConstant:32],
        ]];
        [icon_view release];
    } else {
        UILabel *letters = pc_label(@"MML", [UIFont boldSystemFontOfSize:18], [UIColor whiteColor], NSTextAlignmentCenter);
        [icon_tile addSubview:letters];
        [NSLayoutConstraint activateConstraints:@[
            [letters.centerXAnchor constraintEqualToAnchor:icon_tile.centerXAnchor],
            [letters.centerYAnchor constraintEqualToAnchor:icon_tile.centerYAnchor],
        ]];
        [letters release];
    }
    [NSLayoutConstraint activateConstraints:@[
        [icon_row.heightAnchor constraintEqualToConstant:64],
        [icon_tile.centerXAnchor constraintEqualToAnchor:icon_row.centerXAnchor],
        [icon_tile.centerYAnchor constraintEqualToAnchor:icon_row.centerYAnchor],
        [icon_tile.widthAnchor constraintEqualToConstant:64],
        [icon_tile.heightAnchor constraintEqualToConstant:64],
    ]];
    [stack addArrangedSubview:icon_row];
    [icon_row release];
    [icon_tile release];

    UILabel *title = pc_label(@"Mega Man Legends", [UIFont boldSystemFontOfSize:28], [UIColor whiteColor], NSTextAlignmentCenter);
    [stack addArrangedSubview:title];
    [title release];
    UILabel *subtitle = pc_label(@"Import your own disc image", [UIFont systemFontOfSize:16 weight:UIFontWeightMedium],
                                 [UIColor secondaryLabelColor], NSTextAlignmentCenter);
    [stack addArrangedSubview:subtitle];
    [subtitle release];
    UILabel *explanation = pc_label(
        @"Mega Man Legends does not include the game disc. Import your own legally owned NTSC-U "
        @"(SLUS-00603) disc image to play.\n\nChoose MML.chd, or select MML.cue together with its MML.bin "
        @"file (or a single MML.bin). The image is copied into this app's Documents folder and checked before play.",
        [UIFont systemFontOfSize:14], [UIColor labelColor], NSTextAlignmentCenter);
    [stack addArrangedSubview:explanation];
    [explanation release];

    error_label = pc_label(@"", [UIFont systemFontOfSize:14 weight:UIFontWeightSemibold], [UIColor systemRedColor],
                           NSTextAlignmentCenter);
    error_label.hidden = YES;
    error_label.accessibilityIdentifier = @"import-error";
    [stack addArrangedSubview:error_label];

    status_label = pc_label(@"", [UIFont systemFontOfSize:14], [UIColor secondaryLabelColor], NSTextAlignmentCenter);
    status_label.hidden = YES;
    [stack addArrangedSubview:status_label];

    progress_view = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
    progress_view.translatesAutoresizingMaskIntoConstraints = NO;
    progress_view.progress = 0.0f;
    progress_view.hidden = YES;
    [stack addArrangedSubview:progress_view];

    import_button = pc_button(@"Import Disc Image…", YES);
    [import_button addTarget:self action:@selector(importTapped) forControlEvents:UIControlEventTouchUpInside];
    import_button.accessibilityIdentifier = @"import-button";
    [stack addArrangedSubview:import_button];
    [progress_view.widthAnchor constraintEqualToAnchor:import_button.widthAnchor].active = YES;

    legacy_button = pc_button(@"Import disc found in Documents", NO);
    [legacy_button addTarget:self action:@selector(legacyTapped) forControlEvents:UIControlEventTouchUpInside];
    [stack addArrangedSubview:legacy_button];
    [self updateLegacyButton];

    storage_label = pc_label(@"", [UIFont systemFontOfSize:13], [UIColor secondaryLabelColor], NSTextAlignmentCenter);
    [stack addArrangedSubview:storage_label];

    UILabel *footer = pc_label(@"Your disc image stays on this device. Nothing is uploaded.", [UIFont systemFontOfSize:11],
                               [UIColor tertiaryLabelColor], NSTextAlignmentCenter);
    [stack addArrangedSubview:footer];
    [footer release];

    if (replace_mode) {
        cancel_button = pc_button(@"Cancel", NO);
        [cancel_button addTarget:self action:@selector(cancelTapped) forControlEvents:UIControlEventTouchUpInside];
        [stack addArrangedSubview:cancel_button];
    }

    [scroll release];
    [stack release];

    if (initial_error != nil) {
        [self showError:initial_error];
    }
    [self refreshStorage];
}

- (void)updateLegacyButton {
    if (legacy_button == nil) {
        return;
    }
    if (legacy_chd != nil) {
        pc_set_button_title(legacy_button, @"Import MML.chd found in Documents");
        legacy_button.hidden = NO;
    } else if (legacy_cue != nil && legacy_bin != nil) {
        pc_set_button_title(legacy_button, @"Import MML.cue and MML.bin found in Documents");
        legacy_button.hidden = NO;
    } else {
        legacy_button.hidden = YES;
    }
}

- (void)refreshStorage {
    uint64_t free_bytes = 0;
    char text[48];

    if (storage_label == nil) {
        return;
    }
    if (config_path != nil && pc_import_free_bytes(config_path.UTF8String, &free_bytes) == 0) {
        pc_import_format_size(free_bytes, text, sizeof(text));
        storage_label.text = [NSString stringWithFormat:@"Free space: %s. Imported images live in Documents/%@ PC/import/current.",
                                                        text, @"Mega Man Legends"];
    } else {
        storage_label.text = @"Imported images are stored in this app's Documents folder.";
    }
}

- (void)showError:(NSString *)message {
    if (error_label == nil) {
        return;
    }
    error_label.text = message != nil ? message : @"";
    error_label.hidden = (message == nil || message.length == 0);
}

- (void)setBusy:(BOOL)busy {
    importing = busy;
    import_button.enabled = !busy;
    legacy_button.enabled = !busy;
    cancel_button.enabled = !busy;
    if (busy) {
        progress_view.progress = 0.0f;
        progress_view.hidden = NO;
        status_label.text = @"Copying disc image… 0%";
        status_label.hidden = NO;
        [self showError:nil];
    } else {
        progress_view.hidden = YES;
        status_label.hidden = YES;
    }
}

- (void)updateProgressPercent:(int)percent {
    if (!importing) {
        return;
    }
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    progress_view.progress = (float)percent / 100.0f;
    status_label.text = percent >= 100 ? @"Checking disc image…"
                                       : [NSString stringWithFormat:@"Copying disc image… %d%%", percent];
}

static void pc_ios_import_progress(uint64_t copied, uint64_t total, void *user);

- (void)beginImportPlan:(const PcImportPlan *)plan {
    PcIosImportJob *job;
    dispatch_queue_t queue;

    if (importing) {
        return;
    }
    job = (PcIosImportJob *)calloc(1, sizeof(*job));
    if (job == NULL) {
        [self showError:@"Not enough memory to start the import."];
        return;
    }
    job->controller = [self retain];
    job->plan = *plan;
    snprintf(job->config_path, sizeof(job->config_path), "%s", config_path.UTF8String);
    job->last_percent = -1;
    job->total = plan->total_bytes;
    importing = YES;
    import_button.enabled = NO;
    legacy_button.enabled = NO;
    cancel_button.enabled = NO;
    [self showError:nil];
    progress_view.progress = 0.0f;
    progress_view.hidden = NO;
    status_label.text = @"Copying disc image… 0%";
    status_label.hidden = NO;
    queue = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    dispatch_async(queue, ^{
        char err[PC_IMPORT_ERR_MAX] = "";
        char disc[PC_IMPORT_PATH_MAX] = "";
        int rc = pc_import_run(job->config_path, &job->plan, pc_ios_import_progress, job, disc, sizeof(disc), err,
                               sizeof(err));
        snprintf(job->disc, sizeof(job->disc), "%s", disc);
        snprintf(job->error, sizeof(job->error), "%s", err);
        job->rc = rc;
        dispatch_async(dispatch_get_main_queue(), ^{
            NSString *disc_text = job->disc[0] != 0 ? [NSString stringWithUTF8String:job->disc] : nil;
            NSString *error_text = job->error[0] != 0 ? [NSString stringWithUTF8String:job->error] : nil;
            [job->controller finishImport:job->rc == 0 disc:disc_text error:error_text];
            [job->controller release];
            free(job);
        });
    });
}

static void pc_ios_import_progress(uint64_t copied, uint64_t total, void *user) {
    PcIosImportJob *job = (PcIosImportJob *)user;
    int percent = total != 0 ? (int)((copied * 100u) / total) : 0;
    PcIosImportController *controller;

    if (percent == job->last_percent && copied < total) {
        return;
    }
    job->last_percent = percent;
    controller = [job->controller retain];
    dispatch_async(dispatch_get_main_queue(), ^{
        [controller updateProgressPercent:percent];
        [controller release];
    });
}

- (void)startImportWithPaths:(NSArray<NSString *> *)paths legacy:(BOOL)legacy {
    const char *sources[PC_IMPORT_MAX_SOURCES];
    PcImportPlan plan;
    char err[PC_IMPORT_ERR_MAX] = "";
    NSUInteger count = paths.count;

    if (count < 1) {
        return;
    }
    if (count > PC_IMPORT_MAX_SOURCES) {
        [self showError:@"Choose one disc image at a time: a .chd, or a .cue together with its .bin (or a single .bin)."];
        return;
    }
    for (NSUInteger i = 0; i < count; i++) {
        sources[i] = paths[i].UTF8String;
    }
    if (pc_import_make_plan(sources, (int)count, &plan, err, sizeof(err)) != 0) {
        fprintf(stderr, "pc_game: ios import: rejected: %s\n", err);
        [self showError:[NSString stringWithUTF8String:err]];
        if (!legacy) {
            pc_remove_incoming(config_path);
        }
        return;
    }
    [self beginImportPlan:&plan];
}

- (void)importTapped {
    UIWindowScene *scene = pc_window_scene();
    UIDocumentPickerViewController *picker;
    NSMutableArray<UTType *> *types = [NSMutableArray array];
    NSArray<NSString *> *extensions = @[@"cue", @"bin", @"chd"];

    if (importing || scene == nil) {
        return;
    }
    for (NSString *ext in extensions) {
        UTType *type = [UTType typeWithFilenameExtension:ext];
        if (type != nil) {
            [types addObject:type];
        }
    }
    if (types.count == 0) {
        [self showError:@"This device cannot open the Files picker for disc images."];
        return;
    }
    picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types asCopy:YES];
    picker.delegate = self;
    picker.allowsMultipleSelection = YES;
    picker.modalPresentationStyle = UIModalPresentationFormSheet;
    [self presentViewController:picker animated:YES completion:nil];
    [picker release];
}

- (void)documentPicker:(UIDocumentPickerViewController *)controller didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
    NSString *incoming = pc_import_incoming_dir(config_path);
    NSMutableArray<NSString *> *staged = [NSMutableArray array];
    NSError *fm_error = nil;

    (void)controller;
    if (urls.count < 1 || urls.count > PC_IMPORT_MAX_SOURCES) {
        if (urls.count > PC_IMPORT_MAX_SOURCES) {
            [self showError:@"Choose one disc image at a time: a .chd, or a .cue together with its .bin (or a single .bin)."];
        }
        return;
    }
    if (incoming == nil) {
        [self showError:@"The app's Documents folder is not available."];
        return;
    }
    [[NSFileManager defaultManager] removeItemAtPath:incoming error:nil];
    if (![[NSFileManager defaultManager] createDirectoryAtPath:incoming withIntermediateDirectories:YES attributes:nil
                                    error:&fm_error]) {
        [self showError:[NSString stringWithFormat:@"Cannot prepare the import folder: %@", fm_error.localizedDescription]];
        return;
    }
    for (NSURL *url in urls) {
        NSString *name = url.lastPathComponent;
        NSString *dest;
        NSURL *dest_url;

        if (name == nil || name.length == 0) {
            continue;
        }
        dest = [incoming stringByAppendingPathComponent:name];
        dest_url = [NSURL fileURLWithPath:dest];
        [[NSFileManager defaultManager] removeItemAtURL:dest_url error:nil];
        fm_error = nil;
        if (![[NSFileManager defaultManager] moveItemAtURL:url toURL:dest_url error:&fm_error]) {
            pc_remove_incoming(config_path);
            [self showError:[NSString stringWithFormat:@"Cannot copy the selected file into the app: %@",
                                                       fm_error.localizedDescription]];
            return;
        }
        [staged addObject:dest];
    }
    if (staged.count == 0) {
        pc_remove_incoming(config_path);
        [self showError:@"No file was selected."];
        return;
    }
    [self startImportWithPaths:staged legacy:NO];
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)controller {
    (void)controller;
}

- (void)legacyTapped {
    NSMutableArray<NSString *> *paths = [NSMutableArray array];

    if (importing) {
        return;
    }
    if (legacy_chd != nil) {
        [paths addObject:legacy_chd];
    } else if (legacy_cue != nil && legacy_bin != nil) {
        [paths addObject:legacy_cue];
        [paths addObject:legacy_bin];
    }
    if (paths.count != 0) {
        [self startImportWithPaths:paths legacy:YES];
    }
}

- (void)cancelTapped {
    if (importing) {
        return;
    }
    pc_remove_incoming(config_path);
    if (replace_mode) {
        PcIosImportController *me = [self retain];
        [self dismissViewControllerAnimated:YES completion:^{
            pc_ios_replace_closed(me);
            [me release];
        }];
    } else {
        ios_onboarding_result = 1;
        ios_onboarding_done = 1;
    }
}

- (void)finishImport:(BOOL)ok disc:(NSString *)disc error:(NSString *)message {
    pc_remove_incoming(config_path);
    if (ok) {
        fprintf(stderr, "pc_game: ios import: imported %s -> %s\n",
                disc != nil ? disc.UTF8String : "?", config_path.UTF8String);
        [self refreshStorage];
        if (replace_mode) {
            PcIosImportController *me = [self retain];
            [self dismissViewControllerAnimated:YES completion:^{
                UIViewController *presenter = pc_current_top_view_controller();
                UIAlertController *alert = [UIAlertController alertControllerWithTitle:@"Disc image replaced"
                    message:@"Close and reopen Mega Man Legends to play the new disc image."
                    preferredStyle:UIAlertControllerStyleAlert];
                [alert addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
                if (presenter != nil) {
                    [presenter presentViewController:alert animated:YES completion:nil];
                }
                pc_ios_replace_closed(me);
                [me release];
            }];
        } else {
            status_label.text = @"Disc image validated. Starting Mega Man Legends…";
            progress_view.progress = 1.0f;
            ios_onboarding_result = 0;
            ios_onboarding_done = 1;
        }
        return;
    }
    fprintf(stderr, "pc_game: ios import: rejected: %s\n", message != nil ? message.UTF8String : "unknown error");
    importing = NO;
    import_button.enabled = YES;
    legacy_button.enabled = YES;
    cancel_button.enabled = YES;
    progress_view.hidden = YES;
    status_label.hidden = YES;
    NSString *text = message != nil ? message : @"unknown error";
    if ([text rangeOfString:@"BIN file named by this CUE"].location != NSNotFound) {
        text = @"cannot open the BIN file named by this CUE — select the .cue and the .bin it names together.";
    }
    [self showError:[NSString stringWithFormat:@"Import failed: %@", text]];
    [self refreshStorage];
}

@end

@interface PcIosReplaceGestureTarget : NSObject
- (void)longPressed:(UILongPressGestureRecognizer *)recognizer;
@end

static PcIosImportController *replace_controller;

@implementation PcIosReplaceGestureTarget
- (void)longPressed:(UILongPressGestureRecognizer *)recognizer {
    (void)recognizer;
    if (recognizer.state == UIGestureRecognizerStateBegan) {
        pc_ios_show_replace_menu();
    }
}
@end

static void pc_ios_replace_closed(PcIosImportController *controller) {
    if (replace_controller == controller) {
        replace_controller = nil;
        [controller release];
    }
}

static void pc_ios_start_replace_import(void) {
    UIViewController *top = pc_current_top_view_controller();
    PcIosImportController *controller;

    if (top == nil || replace_controller != nil) {
        return;
    }
    controller = [[PcIosImportController alloc] initWithReplaceMode:YES
        configPath:[NSString stringWithUTF8String:ios_config_path[0] != '\0' ? ios_config_path : ""]
        documentsPath:[NSString stringWithUTF8String:ios_documents_path[0] != '\0' ? ios_documents_path : ""]];
    controller.modalPresentationStyle = UIModalPresentationFullScreen;
    replace_controller = controller;
    [top presentViewController:controller animated:YES completion:nil];
}

void pc_ios_show_replace_menu(void) {
    UIViewController *top = pc_current_top_view_controller();
    UIAlertController *alert;

    if (top == nil || replace_controller != nil || [top isKindOfClass:[UIAlertController class]]) {
        return;
    }
    alert = [UIAlertController alertControllerWithTitle:@"Game Menu"
        message:@"Open settings or replace the imported disc image. A replacement image is used the next time you open Mega Man Legends."
        preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:nil]];
    [alert addAction:[UIAlertAction actionWithTitle:@"Settings" style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        (void)action;
        dispatch_async(dispatch_get_main_queue(), ^{
            pc_ios_settings_open(0);
        });
    }]];
    [alert addAction:[UIAlertAction actionWithTitle:@"Replace Disc Image…" style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        (void)action;
        dispatch_async(dispatch_get_main_queue(), ^{
            pc_ios_start_replace_import();
        });
    }]];
    [top presentViewController:alert animated:YES completion:nil];
}

static int pc_ios_skip_onboarding(void) {
    const char *headless = getenv("MML_IOS_HEADLESS");
    const char *disc = getenv("MML_IOS_DISC");
    const char *cue = getenv("MML_IOS_CUE");
    const char *args = getenv("MML_IOS_ARGS");

    if (headless != NULL && strcmp(headless, "1") == 0) {
        return 1;
    }
    if (disc != NULL && disc[0] != 0) {
        return 1;
    }
    if (cue != NULL && cue[0] != 0) {
        return 1;
    }
    if (args != NULL && args[0] != 0) {
        char copy[1024];
        char *save = NULL;
        char *token;

        if (strlen(args) < sizeof(copy)) {
            snprintf(copy, sizeof(copy), "%s", args);
            for (token = strtok_r(copy, " \t", &save); token != NULL; token = strtok_r(NULL, " \t", &save)) {
                if (strcmp(token, "--cue") == 0 || strcmp(token, "--chd") == 0) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int pc_ios_import_env(const char *config_path, const char *value) {
    char *copy = strdup(value);
    const char *sources[PC_IMPORT_MAX_SOURCES];
    int count = 0;
    char *save = NULL;
    char *token;
    PcImportPlan plan;
    char err[PC_IMPORT_ERR_MAX] = "";
    char disc[PC_IMPORT_PATH_MAX] = "";

    /* This is the test-only import hook: on a rejected file stop before the game with exit status 2 (the same
     * setup-error status the desktop player uses for an unusable disc), so scripts can assert the reason. */
    if (copy == NULL) {
        fprintf(stderr, "pc_game: ios import: out of memory\n");
        fflush(stderr);
        exit(2);
    }
    for (token = strtok_r(copy, ":", &save); token != NULL; token = strtok_r(NULL, ":", &save)) {
        if (count >= PC_IMPORT_MAX_SOURCES) {
            count++;
            break;
        }
        sources[count++] = token;
    }
    if (count < 1 || count > PC_IMPORT_MAX_SOURCES) {
        free(copy);
        fprintf(stderr, "pc_game: ios import: MML_IOS_IMPORT_SOURCE needs one .chd/.bin path or a .cue:.bin pair\n");
        fflush(stderr);
        exit(2);
    }
    if (pc_import_make_plan(sources, count, &plan, err, sizeof(err)) != 0) {
        free(copy);
        fprintf(stderr, "pc_game: ios import: rejected: %s\n", err);
        fflush(stderr);
        exit(2);
    }
    if (pc_import_run(config_path, &plan, NULL, NULL, disc, sizeof(disc), err, sizeof(err)) != 0) {
        free(copy);
        fprintf(stderr, "pc_game: ios import: rejected: %s\n", err);
        fflush(stderr);
        exit(2);
    }
    free(copy);
    fprintf(stderr, "pc_game: ios import: imported %s -> %s\n", disc, config_path);
    return 0;
}

int pc_ios_first_run(const char *config_path, const char *documents) {
    const char *env_import;

    @autoreleasepool {
        if (config_path != NULL) {
            snprintf(ios_config_path, sizeof(ios_config_path), "%s", config_path);
        }
        if (documents != NULL) {
            snprintf(ios_documents_path, sizeof(ios_documents_path), "%s", documents);
        }
        env_import = getenv("MML_IOS_IMPORT_SOURCE");
        if (env_import != NULL && env_import[0] != 0) {
            return pc_ios_import_env(config_path, env_import);
        }
        if (pc_ios_skip_onboarding()) {
            fprintf(stderr, "pc_game: ios disc: onboarding skipped (explicit disc/headless/args override)\n");
            return 0;
        }
        {
            char disc[PC_IMPORT_PATH_MAX] = "";
            char reason[PC_IMPORT_ERR_MAX] = "";
            PcImportDiscState state = pc_import_check_config(config_path, disc, sizeof(disc), reason, sizeof(reason));

            if (state == PC_IMPORT_DISC_OK) {
                fprintf(stderr, "pc_game: ios disc: configured image valid: %s\n", disc);
                return 0;
            }
            if (state == PC_IMPORT_DISC_INVALID) {
                fprintf(stderr, "pc_game: ios disc: configured image unusable: %s\n", reason);
            } else {
                fprintf(stderr, "pc_game: ios disc: no disc configured; showing onboarding\n");
            }
            {
                UIWindowScene *scene = pc_window_scene();
                UIWindow *window;
                PcIosImportController *controller;
                NSString *error_text = nil;
                NSString *legacy_cue = nil, *legacy_bin = nil, *legacy_chd = nil;
                NSString *docs = documents != NULL ? [NSString stringWithUTF8String:documents] : nil;
                NSFileManager *fm = [NSFileManager defaultManager];

                if (scene == nil) {
                    fprintf(stderr, "pc_game: ios onboarding: no UI window scene is available\n");
                    return -1;
                }
                if (state == PC_IMPORT_DISC_INVALID) {
                    error_text = [NSString stringWithFormat:@"The saved disc image could not be used: %s. Import a disc image to continue.",
                                                           reason];
                }
                if (docs != nil) {
                    NSString *cue = [docs stringByAppendingPathComponent:@"MML.cue"];
                    NSString *bin = [docs stringByAppendingPathComponent:@"MML.bin"];
                    NSString *chd = [docs stringByAppendingPathComponent:@"MML.chd"];
                    if ([fm fileExistsAtPath:chd]) {
                        legacy_chd = chd;
                    }
                    if ([fm fileExistsAtPath:cue] && [fm fileExistsAtPath:bin]) {
                        legacy_cue = cue;
                        legacy_bin = bin;
                    }
                }
                controller = [[PcIosImportController alloc] initWithReplaceMode:NO
                    configPath:[NSString stringWithUTF8String:config_path] documentsPath:docs];
                [controller setInitialError:error_text];
                [controller setLegacyCue:legacy_cue bin:legacy_bin chd:legacy_chd];
                window = [[UIWindow alloc] initWithWindowScene:scene];
                window.frame = scene.coordinateSpace.bounds;
                window.windowLevel = UIWindowLevelNormal + 1.0;
                window.rootViewController = controller;
                [window makeKeyAndVisible];
                ios_onboarding_done = 0;
                ios_onboarding_result = 0;
                fprintf(stderr, "pc_game: ios onboarding: shown (import picker ready)\n");
                while (!ios_onboarding_done) {
                    @autoreleasepool {
                        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
                                                beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
                    }
                }
                window.hidden = YES;
                window.rootViewController = nil;
                [window release];
                [controller release];
                fprintf(stderr, "pc_game: ios onboarding: finished result=%d\n", ios_onboarding_result);
                return ios_onboarding_result == 0 ? 0 : -1;
            }
        }
    }
}


/* ---- Touch controls overlay and haptics (issue #29) ---- */

static UIBezierPath *pc_touch_triangle_path(CGFloat cx, CGFloat cy, CGFloat size, int dir) {
    UIBezierPath *path = [UIBezierPath bezierPath];

    switch (dir) {
        case 0: /* up */
            [path moveToPoint:CGPointMake(cx, cy - size)];
            [path addLineToPoint:CGPointMake(cx + size, cy + size * 0.75)];
            [path addLineToPoint:CGPointMake(cx - size, cy + size * 0.75)];
            break;
        case 1: /* down */
            [path moveToPoint:CGPointMake(cx, cy + size)];
            [path addLineToPoint:CGPointMake(cx + size, cy - size * 0.75)];
            [path addLineToPoint:CGPointMake(cx - size, cy - size * 0.75)];
            break;
        case 2: /* left */
            [path moveToPoint:CGPointMake(cx - size, cy)];
            [path addLineToPoint:CGPointMake(cx + size * 0.75, cy + size)];
            [path addLineToPoint:CGPointMake(cx + size * 0.75, cy - size)];
            break;
        default: /* right */
            [path moveToPoint:CGPointMake(cx + size, cy)];
            [path addLineToPoint:CGPointMake(cx - size * 0.75, cy + size)];
            [path addLineToPoint:CGPointMake(cx - size * 0.75, cy - size)];
            break;
    }
    [path closePath];
    return path;
}

@interface PcIosTouchOverlayView : UIView
@end

@implementation PcIosTouchOverlayView

- (BOOL)pointInside:(CGPoint)point withEvent:(UIEvent *)event {
    (void)point;
    (void)event;
    return NO;    /* never consume touches: SDL's view underneath receives the multi-touch events */
}

- (void)drawRect:(CGRect)rect {
    PcTouchConfig cfg;
    PcTouchLayout layout;
    PcTouchSnapshot snap;
    CGFloat W, H;
    int target;

    (void)rect;
    if (!pc_pad_sdl_touch_state(&cfg, &layout, &snap) || !cfg.enabled) {
        return;
    }
    W = self.bounds.size.width;
    H = self.bounds.size.height;
    if (W <= 0.0 || H <= 0.0) {
        return;
    }
    for (target = 1; target < PC_TOUCH_TARGET_COUNT; target++) {
        PcTouchRegion r = layout.region[target];
        CGFloat cx, cy, radius;
        BOOL down, active;
        UIBezierPath *circle;
        UIColor *fill;
        NSString *label = nil;
        CGFloat label_scale = 0.62;

        if (!r.present || target == PC_TOUCH_TARGET_CAMERA) {
            continue;
        }
        cx = (CGFloat)r.cx * W;
        cy = (CGFloat)r.cy * H;
        radius = ((CGFloat)r.rx * W + (CGFloat)r.ry * H) * 0.5;
        if (radius < 4.0) {
            continue;
        }
        active = (snap.active_targets & PC_TOUCH_TARGET_BIT(target)) != 0;
        if (target == PC_TOUCH_TARGET_DPAD || target == PC_TOUCH_TARGET_ANALOG ||
            target == PC_TOUCH_TARGET_ROTARY) {
            UIBezierPath *base = [UIBezierPath bezierPathWithOvalInRect:CGRectMake(cx - radius, cy - radius, radius * 2.0, radius * 2.0)];

            [[UIColor colorWithWhite:1.0 alpha:active ? 0.18 : 0.10] setFill];
            [base fill];
            [[UIColor colorWithWhite:1.0 alpha:active ? 0.85 : 0.45] setStroke];
            base.lineWidth = 1.5;
            [base stroke];
            if (target == PC_TOUCH_TARGET_ROTARY) {
                static const int dirs[4] = {0, 1, 2, 3};
                static const unsigned bits[4] = {PC_PAD_UP, PC_PAD_DOWN, PC_PAD_LEFT, PC_PAD_RIGHT};
                const CGFloat kPi = 3.14159265358979323846;

                /* Outer ring with rotation ticks; the sector under the thumb is highlighted. */
                for (int tick = 0; tick < 16; tick++) {
                    CGFloat a = (CGFloat)tick * (2.0 * kPi / 16.0);
                    CGFloat c = cosf((float)a), sn = sinf((float)a);
                    CGFloat ix = cx + c * radius * 0.84;
                    CGFloat iy = cy + sn * radius * 0.84;
                    CGFloat ox = cx + c * radius * 0.98;
                    CGFloat oy = cy + sn * radius * 0.98;
                    float diff = fabsf(atan2f(sinf((float)(a - (CGFloat)snap.rotary_angle)),
                                              cosf((float)(a - (CGFloat)snap.rotary_angle))));
                    BOOL near = active && snap.rotary_radius >= 0.05f && diff < (float)(kPi / 8.0);
                    UIBezierPath *line = [UIBezierPath bezierPath];

                    [line moveToPoint:CGPointMake(ix, iy)];
                    [line addLineToPoint:CGPointMake(ox, oy)];
                    line.lineWidth = near ? 2.4 : 1.2;
                    [[UIColor colorWithWhite:1.0 alpha:near ? 0.95 : (active ? 0.48 : 0.26)] setStroke];
                    [line stroke];
                }
                /* Radial arrows (8-way diagonal shows both adjacent arrows). */
                for (int d = 0; d < 4; d++) {
                    CGFloat ax = cx + (dirs[d] == 2 ? -radius * 0.48 : dirs[d] == 3 ? radius * 0.48 : 0.0);
                    CGFloat ay = cy + (dirs[d] == 0 ? -radius * 0.48 : dirs[d] == 1 ? radius * 0.48 : 0.0);
                    BOOL on = (snap.mask & bits[d]) != 0;
                    UIBezierPath *arrow = pc_touch_triangle_path(ax, ay, radius * 0.17, dirs[d]);

                    [[UIColor colorWithWhite:1.0 alpha:on ? 0.98 : 0.36] setFill];
                    [arrow fill];
                }
                /* Engaged camera turn: a thick arc with an arrowhead around the ring (warm = R1/clockwise,
                 * cool = L1/counter-clockwise), bright while the held/pulsed bit is down. */
                if (snap.rotary_dir != 0) {
                    BOOL r1 = snap.rotary_dir > 0;
                    BOOL pressed = (snap.mask & (r1 ? PC_PAD_R1 : PC_PAD_L1)) != 0;
                    CGFloat a0 = r1 ? -kPi * 0.82 : -kPi * 0.18;
                    CGFloat a1 = r1 ? -kPi * 0.18 : -kPi * 0.82;
                    CGFloat ar = radius * 0.72;
                    UIBezierPath *arc = [UIBezierPath bezierPathWithArcCenter:CGPointMake(cx, cy)
                                                                       radius:ar
                                                                   startAngle:a0
                                                                     endAngle:a1
                                                                    clockwise:!r1];
                    CGFloat end = a1;
                    CGFloat sign = r1 ? 1.0 : -1.0;
                    CGFloat tx = cx + cosf((float)end) * ar;
                    CGFloat ty = cy + sinf((float)end) * ar;
                    CGFloat vx = -sinf((float)end) * sign;
                    CGFloat vy = cosf((float)end) * sign;
                    CGFloat nx = -vy, ny = vx;
                    UIBezierPath *head = [UIBezierPath bezierPath];
                    UIColor *cam = r1 ? [UIColor colorWithRed:1.0 green:0.62 blue:0.18 alpha:1.0]
                                      : [UIColor colorWithRed:0.20 green:0.78 blue:1.0 alpha:1.0];

                    [[cam colorWithAlphaComponent:pressed ? 0.95 : 0.55] setStroke];
                    arc.lineWidth = radius * (pressed ? 0.10 : 0.07);
                    arc.lineCapStyle = kCGLineCapRound;
                    [arc stroke];
                    [head moveToPoint:CGPointMake(tx + vx * radius * 0.15, ty + vy * radius * 0.15)];
                    [head addLineToPoint:CGPointMake(tx - vx * radius * 0.08 + nx * radius * 0.11,
                                                     ty - vy * radius * 0.08 + ny * radius * 0.11)];
                    [head addLineToPoint:CGPointMake(tx - vx * radius * 0.08 - nx * radius * 0.11,
                                                     ty - vy * radius * 0.08 - ny * radius * 0.11)];
                    [head closePath];
                    [[cam colorWithAlphaComponent:pressed ? 0.95 : 0.55] setFill];
                    [head fill];
                }
                {
                    CGFloat kx = cx + (CGFloat)snap.stick_x * radius * 0.36;
                    CGFloat ky = cy + (CGFloat)snap.stick_y * radius * 0.36;
                    UIBezierPath *knob = [UIBezierPath bezierPathWithOvalInRect:CGRectMake(kx - radius * 0.34, ky - radius * 0.34,
                                                                                         radius * 0.68, radius * 0.68)];

                    [[UIColor colorWithWhite:1.0 alpha:active ? 0.58 : 0.28] setFill];
                    [knob fill];
                    [[UIColor colorWithWhite:1.0 alpha:0.78] setStroke];
                    knob.lineWidth = 1.5;
                    [knob stroke];
                }
            } else if (target == PC_TOUCH_TARGET_ANALOG) {
                CGFloat kx = cx + (CGFloat)snap.stick_x * radius * 0.38;
                CGFloat ky = cy + (CGFloat)snap.stick_y * radius * 0.38;
                UIBezierPath *knob = [UIBezierPath bezierPathWithOvalInRect:CGRectMake(kx - radius * 0.36, ky - radius * 0.36,
                                                                                     radius * 0.72, radius * 0.72)];

                [[UIColor colorWithWhite:1.0 alpha:active ? 0.55 : 0.28] setFill];
                [knob fill];
                [[UIColor colorWithWhite:1.0 alpha:0.75] setStroke];
                knob.lineWidth = 1.5;
                [knob stroke];
                for (int d = 0; d < 4; d++) {
                    CGFloat ax = cx + (d == 2 ? -radius * 0.72 : d == 3 ? radius * 0.72 : 0.0);
                    CGFloat ay = cy + (d == 0 ? -radius * 0.72 : d == 1 ? radius * 0.72 : 0.0);
                    UIBezierPath *arrow = pc_touch_triangle_path(ax, ay, radius * 0.11, d);

                    [[UIColor colorWithWhite:1.0 alpha:0.45] setFill];
                    [arrow fill];
                }
            } else {
                static const int dirs[4] = {0, 1, 2, 3};
                static const unsigned bits[4] = {PC_PAD_UP, PC_PAD_DOWN, PC_PAD_LEFT, PC_PAD_RIGHT};

                for (int d = 0; d < 4; d++) {
                    CGFloat ax = cx + (dirs[d] == 2 ? -radius * 0.46 : dirs[d] == 3 ? radius * 0.46 : 0.0);
                    CGFloat ay = cy + (dirs[d] == 0 ? -radius * 0.46 : dirs[d] == 1 ? radius * 0.46 : 0.0);
                    BOOL on = (snap.mask & bits[d]) != 0;
                    UIBezierPath *arrow = pc_touch_triangle_path(ax, ay, radius * 0.22, dirs[d]);

                    [[UIColor colorWithWhite:1.0 alpha:on ? 0.98 : 0.42] setFill];
                    [arrow fill];
                }
            }
            continue;
        }
        down = (snap.mask & (target == PC_TOUCH_TARGET_CROSS ? PC_PAD_CROSS :
                             target == PC_TOUCH_TARGET_CIRCLE ? PC_PAD_CIRCLE :
                             target == PC_TOUCH_TARGET_SQUARE ? PC_PAD_SQUARE :
                             target == PC_TOUCH_TARGET_TRIANGLE ? PC_PAD_TRIANGLE :
                             target == PC_TOUCH_TARGET_L1 ? PC_PAD_L1 :
                             target == PC_TOUCH_TARGET_L2 ? PC_PAD_L2 :
                             target == PC_TOUCH_TARGET_R1 ? PC_PAD_R1 :
                             target == PC_TOUCH_TARGET_R2 ? PC_PAD_R2 :
                             target == PC_TOUCH_TARGET_START ? PC_PAD_START : PC_PAD_SELECT)) != 0;
        switch (target) {
            case PC_TOUCH_TARGET_CROSS:
                fill = [UIColor colorWithRed:0.20 green:0.62 blue:0.95 alpha:down ? 0.92 : 0.42];
                label = @"✕";
                label_scale = 0.85;
                break;
            case PC_TOUCH_TARGET_CIRCLE:
                fill = [UIColor colorWithRed:0.92 green:0.28 blue:0.32 alpha:down ? 0.92 : 0.42];
                label = @"○";
                label_scale = 0.90;
                break;
            case PC_TOUCH_TARGET_SQUARE:
                fill = [UIColor colorWithRed:0.86 green:0.42 blue:0.76 alpha:down ? 0.92 : 0.42];
                label = @"□";
                label_scale = 0.86;
                break;
            case PC_TOUCH_TARGET_TRIANGLE:
                fill = [UIColor colorWithRed:0.24 green:0.82 blue:0.52 alpha:down ? 0.92 : 0.42];
                label = @"△";
                label_scale = 0.86;
                break;
            case PC_TOUCH_TARGET_L1:
                fill = [UIColor colorWithWhite:1.0 alpha:down ? 0.80 : 0.30];
                label = @"L1";
                break;
            case PC_TOUCH_TARGET_L2:
                fill = [UIColor colorWithWhite:1.0 alpha:down ? 0.80 : 0.30];
                label = @"L2";
                break;
            case PC_TOUCH_TARGET_R1:
                fill = [UIColor colorWithWhite:1.0 alpha:down ? 0.80 : 0.30];
                label = @"R1";
                break;
            case PC_TOUCH_TARGET_R2:
                fill = [UIColor colorWithWhite:1.0 alpha:down ? 0.80 : 0.30];
                label = @"R2";
                break;
            case PC_TOUCH_TARGET_START:
                fill = [UIColor colorWithWhite:1.0 alpha:down ? 0.80 : 0.32];
                label = @"START";
                label_scale = 0.38;
                break;
            default:
                fill = [UIColor colorWithWhite:1.0 alpha:down ? 0.80 : 0.32];
                label = @"SELECT";
                label_scale = 0.38;
                break;
        }
        circle = [UIBezierPath bezierPathWithOvalInRect:CGRectMake(cx - radius, cy - radius, radius * 2.0, radius * 2.0)];
        [fill setFill];
        [circle fill];
        [[UIColor colorWithWhite:1.0 alpha:down ? 0.98 : (active ? 0.75 : 0.45)] setStroke];
        circle.lineWidth = down ? 2.0 : 1.5;
        [circle stroke];
        if (label != nil) {
            CGFloat font_size = radius * label_scale;
            UIFont *font;
            NSDictionary<NSAttributedStringKey, id> *attrs;
            CGSize text_size;

            if (font_size < 8.0) font_size = 8.0;
            font = [UIFont systemFontOfSize:font_size weight:UIFontWeightSemibold];
            attrs = @{ NSFontAttributeName: font,
                       NSForegroundColorAttributeName: [UIColor colorWithWhite:1.0 alpha:down ? 1.0 : 0.85] };
            text_size = [label sizeWithAttributes:attrs];
            [label drawAtPoint:CGPointMake(cx - text_size.width * 0.5, cy - text_size.height * 0.5) withAttributes:attrs];
        }
    }
}

@end

@class PcIosSettingsController;
@class PcIosSettingsButtonTarget;
static PcIosTouchOverlayView *touch_overlay_view;
static PcUserConfig *settings_config;
static char settings_config_path[PC_USER_PATH_MAX];
static PcIosSettingsHost settings_host;
static int settings_open;
static PcIosSettingsController *settings_controller;
static UIButton *settings_button;
static PcIosSettingsButtonTarget *settings_button_target;

void pc_ios_touch_overlay_install(void *sdl_window) {
    @autoreleasepool {
        SDL_Window *window;
        UIWindow *uiwindow;
        UIViewController *controller;
        UIView *root;
        PcIosTouchOverlayView *view;

        if (touch_overlay_view != nil || sdl_window == NULL) {
            return;
        }
        window = (SDL_Window *)sdl_window;
        uiwindow = (__bridge UIWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                                              SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, NULL);
        controller = uiwindow != nil ? uiwindow.rootViewController : nil;
        root = controller != nil ? controller.view : nil;
        if (root == nil) {
            return;
        }
        view = [[PcIosTouchOverlayView alloc] initWithFrame:root.bounds];
        view.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        view.backgroundColor = [UIColor clearColor];
        view.opaque = NO;
        view.userInteractionEnabled = NO;
        view.multipleTouchEnabled = NO;
        view.accessibilityIdentifier = @"touch-overlay";
        [root addSubview:view];
        touch_overlay_view = view;
        pc_ios_touch_overlay_refresh();
        PC_LOG_INFO("touch", "overlay install root=%.0fx%.0f view=%.0fx%.0f uiwin=%.0fx%.0f",
                    root.bounds.size.width, root.bounds.size.height, view.bounds.size.width, view.bounds.size.height,
                    uiwindow.bounds.size.width, uiwindow.bounds.size.height);
        fprintf(stderr, "pc_game: ios touch: overlay installed\n");
    }
}

void pc_ios_touch_overlay_refresh(void) {
    PcTouchConfig cfg;
    PcTouchLayout layout;
    PcTouchSnapshot snap;

    if (touch_overlay_view == nil) {
        return;
    }
    if (![NSThread isMainThread]) {
        return;
    }
    @autoreleasepool {
        (void)pc_pad_sdl_touch_state(&cfg, &layout, &snap);
        touch_overlay_view.hidden = settings_open || !cfg.enabled;
        touch_overlay_view.alpha = (CGFloat)cfg.opacity / 100.0;
        [touch_overlay_view setNeedsDisplay];
    }
}

void pc_ios_touch_overlay_remove(void) {
    @autoreleasepool {
        if (touch_overlay_view != nil) {
            [touch_overlay_view removeFromSuperview];
            [touch_overlay_view release];
            touch_overlay_view = nil;
        }
        if (settings_button != nil) {
            [settings_button removeFromSuperview];
            [settings_button release];
            settings_button = nil;
        }
    }
}

void pc_ios_haptic_tap(void) {
    static UIImpactFeedbackGenerator *generator;

    if (![NSThread isMainThread]) {
        return;
    }
    @autoreleasepool {
        if (generator == nil) {
            generator = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight];
        }
        [generator prepare];
        [generator impactOccurred];
    }
}


/* ---- Native settings panel (issue #34) ---- */

@class PcIosSettingsController;
@class PcIosSettingTarget;
@class PcIosSettingsButtonTarget;

static void pc_ios_settings_complete_close(PcIosSettingsController *controller);

static UILabel *pc_slabel(NSString *text, UIFont *font, UIColor *color) {
    UILabel *label = [[[UILabel alloc] init] autorelease];

    label.text = text;
    label.font = font;
    label.textColor = color;
    label.numberOfLines = 0;
    label.adjustsFontForContentSizeCategory = YES;
    label.translatesAutoresizingMaskIntoConstraints = NO;
    return label;
}

static UIButton *pc_sbutton(NSString *title, BOOL filled) {
    UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
    UIButtonConfiguration *config = filled ? [UIButtonConfiguration filledButtonConfiguration]
                                           : [UIButtonConfiguration grayButtonConfiguration];
    config.title = title;
    config.cornerStyle = UIButtonConfigurationCornerStyleMedium;
    button.configuration = config;
    button.translatesAutoresizingMaskIntoConstraints = NO;
    return button;
}

static NSString *pc_schoice_title(const char *choice) {
    NSString *text = [NSString stringWithUTF8String:choice != NULL ? choice : ""];

    if (text.length == 0) return text;
    text = [text stringByReplacingOccurrencesOfString:@"_" withString:@" "];
    return [[[text substringToIndex:1] uppercaseString] stringByAppendingString:[text substringFromIndex:1]];
}

static NSString *pc_sint_text(const PcSettingDescriptor *d, int value) {
    if (d->unit != NULL && strcmp(d->unit, "%") == 0) return [NSString stringWithFormat:@"%d%%", value];
    if (d->unit != NULL && d->unit[0] != 0) return [NSString stringWithFormat:@"%d %s", value, d->unit];
    return [NSString stringWithFormat:@"%d", value];
}

static NSString *pc_sfloat_text(const PcSettingDescriptor *d, float value) {
    if (d->unit != NULL && d->unit[0] != 0) return [NSString stringWithFormat:@"%.2f %s", (double)value, d->unit];
    return [NSString stringWithFormat:@"%.2f", (double)value];
}

static int pc_ios_settings_get_value(int index, char *out, size_t size) {
    const PcSettingDescriptor *d = pc_settings_at(index);

    if (d == NULL) return -1;
    if (settings_config != NULL) return pc_settings_get(settings_config, index, out, size);
    if (out == NULL || size == 0 || d->default_value == NULL) return -1;
    snprintf(out, size, "%s", d->default_value);
    return 0;
}

@interface PcIosSettingsController : UIViewController {
@public
    UIScrollView *sidebar_scroll;
    UIStackView *sidebar_stack;
    NSMutableArray<UIButton *> *sidebar_buttons;
    UIScrollView *content_scroll;
    UIStackView *content_stack;
    UIButton *done_button;
    UILabel *page_title_label;
    UILabel *page_subtitle_label;
    UILabel *status_label;
    UILabel *motion_status_label;
    NSMutableArray<PcIosSettingTarget *> *targets;
    NSArray<NSString *> *script_steps;
    NSTimer *save_timer;
    NSTimer *refresh_timer;
    NSTimer *script_timer;
    int current_section;
    int initial_section;
    NSUInteger script_index;
    BOOL dirty;
    BOOL closing;
    BOOL script_started;
}
- (instancetype)initWithSection:(int)section;
- (void)setSetting:(int)index value:(const char *)value saveNow:(BOOL)saveNow;
- (void)performActionForIndex:(int)index;
- (void)saveNow;
- (BOOL)isDirty;
- (void)showStatus:(NSString *)text error:(BOOL)error;
- (void)closePanel;
@end

@interface PcIosSettingTarget : NSObject {
@public
    int index;
    PcIosSettingsController *controller;
    const PcSettingDescriptor *desc;
    UILabel *value_label;
    UISlider *slider;
    UIStepper *stepper;
    UISegmentedControl *segmented;
    UIButton *menu_button;
    UITextField *text_field;
}
- (instancetype)initWithIndex:(int)index controller:(PcIosSettingsController *)controller;
- (void)switchChanged:(UISwitch *)sender;
- (void)sliderChanged:(UISlider *)sender;
- (void)sliderEnded:(UISlider *)sender;
- (void)stepperChanged:(UIStepper *)sender;
- (void)segmentChanged:(UISegmentedControl *)sender;
- (void)chooseMenuIdentifier:(NSString *)identifier;
- (void)textEnded:(UITextField *)sender;
- (void)actionTapped:(UIButton *)sender;
- (void)refreshMenuWithValue:(const char *)value;
@end

@implementation PcIosSettingTarget

- (instancetype)initWithIndex:(int)i controller:(PcIosSettingsController *)c {
    self = [super init];
    if (self != nil) {
        index = i;
        controller = c;
        desc = pc_settings_at(i);
    }
    return self;
}

- (void)updateIntegerDisplay:(int)value {
    if (value_label != nil) value_label.text = pc_sint_text(desc, value);
    if (slider != nil) slider.value = (float)value;
    if (stepper != nil) stepper.value = (double)value;
}

- (void)switchChanged:(UISwitch *)sender {
    char text[8];

    (void)sender;
    (void)snprintf(text, sizeof(text), "%d", sender.isOn ? 1 : 0);
    if (value_label != nil) value_label.text = sender.isOn ? @"On" : @"Off";
    [controller setSetting:index value:text saveNow:YES];
}

- (void)sliderChanged:(UISlider *)sender {
    char text[64];

    if (desc == NULL) return;
    if (desc->kind == PC_SETTING_KIND_FLOAT) {
        float value = sender.value;
        if (value_label != nil) value_label.text = pc_sfloat_text(desc, value);
        snprintf(text, sizeof(text), "%.4f", (double)value);
        [controller setSetting:index value:text saveNow:NO];
        return;
    }
    {
        int value = (int)lroundf(sender.value);
        int step = desc->step > 0 ? desc->step : 1;
        int base = desc->min;
        value = base + (int)lround((double)(value - base) / (double)step) * step;
        if (value < desc->min) value = desc->min;
        if (value > desc->max) value = desc->max;
        [self updateIntegerDisplay:value];
        snprintf(text, sizeof(text), "%d", value);
        [controller setSetting:index value:text saveNow:NO];
    }
}

- (void)sliderEnded:(UISlider *)sender {
    (void)sender;
    [controller saveNow];
}

- (void)stepperChanged:(UIStepper *)sender {
    char text[64];
    int value = (int)sender.value;

    [self updateIntegerDisplay:value];
    snprintf(text, sizeof(text), "%d", value);
    [controller setSetting:index value:text saveNow:YES];
}

- (void)segmentChanged:(UISegmentedControl *)sender {
    if (desc == NULL || desc->choices == NULL) return;
    NSInteger selected = sender.selectedSegmentIndex;
    if (selected < 0 || selected >= desc->choice_count) return;
    [controller setSetting:index value:desc->choices[selected] saveNow:YES];
}

- (void)chooseMenuIdentifier:(NSString *)identifier {
    if (identifier == nil) return;
    [controller setSetting:index value:identifier.UTF8String saveNow:YES];
    [self refreshMenuWithValue:identifier.UTF8String];
}

- (void)refreshMenuWithValue:(const char *)value {
    NSMutableArray<UIMenuElement *> *actions = [NSMutableArray array];
    PcIosSettingTarget *target = self;

    if (desc == NULL || desc->choices == NULL || menu_button == nil) return;
    for (int i = 0; i < desc->choice_count; i++) {
        const char *choice = desc->choices[i];
        NSString *title = pc_schoice_title(choice);
        UIAction *action = [UIAction actionWithTitle:title image:nil identifier:[NSString stringWithUTF8String:choice]
                                               handler:^(UIAction *selected) {
            (void)selected;
            [target chooseMenuIdentifier:selected.identifier];
        }];
        if (value != NULL && strcmp(value, choice) == 0) action.state = UIMenuElementStateOn;
        [actions addObject:action];
    }
    menu_button.menu = [UIMenu menuWithChildren:actions];
    menu_button.showsMenuAsPrimaryAction = YES;
    UIButtonConfiguration *config = menu_button.configuration;
    config.title = pc_schoice_title(value != NULL ? value : "");
    menu_button.configuration = config;
}

- (void)textEnded:(UITextField *)sender {
    [controller setSetting:index value:sender.text.UTF8String saveNow:YES];
}

- (void)actionTapped:(UIButton *)sender {
    (void)sender;
    [controller performActionForIndex:index];
}

@end

@implementation PcIosSettingsController

- (instancetype)initWithSection:(int)section {
    self = [super initWithNibName:nil bundle:nil];
    if (self != nil) {
        self.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
        initial_section = section >= 0 && section < PC_SETTING_SECTION_COUNT ? section : 0;
        current_section = -1;
    }
    return self;
}

- (void)dealloc {
    [sidebar_scroll release];
    [sidebar_stack release];
    [sidebar_buttons release];
    [content_scroll release];
    [content_stack release];
    [done_button release];
    [targets release];
    [script_steps release];
    [save_timer invalidate];
    [refresh_timer invalidate];
    [script_timer invalidate];
    [super dealloc];
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithRed:0.05 green:0.07 blue:0.13 alpha:1.0];
    self.view.accessibilityIdentifier = @"settings-panel";

    UIView *header = [[[UIView alloc] init] autorelease];
    header.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:header];

    UIStackView *heading = [[[UIStackView alloc] init] autorelease];
    heading.axis = UILayoutConstraintAxisVertical;
    heading.alignment = UIStackViewAlignmentLeading;
    heading.spacing = 2;
    heading.translatesAutoresizingMaskIntoConstraints = NO;
    [header addSubview:heading];
    UILabel *title = pc_slabel(@"Settings", [UIFont boldSystemFontOfSize:24], [UIColor whiteColor]);
    title.accessibilityIdentifier = @"settings-title";
    [heading addArrangedSubview:title];
    UILabel *hint = pc_slabel(@"Live controls apply immediately; restart badges mark changes used next launch.",
                              [UIFont preferredFontForTextStyle:UIFontTextStyleCaption1], [UIColor secondaryLabelColor]);
    [heading addArrangedSubview:hint];

    done_button = pc_button(@"Done", YES);
    done_button.accessibilityIdentifier = @"settings-done";
    [done_button addTarget:self action:@selector(doneTapped:) forControlEvents:UIControlEventTouchUpInside];
    [header addSubview:done_button];

    status_label = pc_slabel(@"Changes save automatically.", [UIFont preferredFontForTextStyle:UIFontTextStyleCaption1],
                             [UIColor secondaryLabelColor]);
    status_label.accessibilityIdentifier = @"settings-status";
    [self.view addSubview:status_label];

    sidebar_scroll = [[UIScrollView alloc] init];
    sidebar_scroll.translatesAutoresizingMaskIntoConstraints = NO;
    sidebar_scroll.alwaysBounceVertical = YES;
    sidebar_scroll.showsVerticalScrollIndicator = YES;
    sidebar_scroll.accessibilityIdentifier = @"settings-tabs";
    [self.view addSubview:sidebar_scroll];

    sidebar_stack = [[UIStackView alloc] init];
    sidebar_stack.axis = UILayoutConstraintAxisVertical;
    sidebar_stack.alignment = UIStackViewAlignmentFill;
    sidebar_stack.spacing = 6;
    sidebar_stack.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar_scroll addSubview:sidebar_stack];

    content_scroll = [[UIScrollView alloc] init];
    content_scroll.translatesAutoresizingMaskIntoConstraints = NO;
    content_scroll.alwaysBounceVertical = YES;
    content_scroll.showsVerticalScrollIndicator = YES;
    content_scroll.accessibilityIdentifier = @"settings-scroll";
    [self.view addSubview:content_scroll];

    content_stack = [[UIStackView alloc] init];
    content_stack.axis = UILayoutConstraintAxisVertical;
    content_stack.alignment = UIStackViewAlignmentFill;
    content_stack.spacing = 8;
    content_stack.translatesAutoresizingMaskIntoConstraints = NO;
    [content_scroll addSubview:content_stack];

    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [header.topAnchor constraintEqualToAnchor:safe.topAnchor constant:2],
        [header.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:8],
        [header.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-8],
        [header.heightAnchor constraintGreaterThanOrEqualToConstant:52],
        [heading.leadingAnchor constraintEqualToAnchor:header.leadingAnchor constant:4],
        [heading.topAnchor constraintEqualToAnchor:header.topAnchor constant:2],
        [heading.bottomAnchor constraintEqualToAnchor:header.bottomAnchor constant:-2],
        [heading.trailingAnchor constraintLessThanOrEqualToAnchor:done_button.leadingAnchor constant:-8],
        [done_button.trailingAnchor constraintEqualToAnchor:header.trailingAnchor],
        [done_button.centerYAnchor constraintEqualToAnchor:header.centerYAnchor],
        [done_button.widthAnchor constraintGreaterThanOrEqualToConstant:76],
        [done_button.heightAnchor constraintGreaterThanOrEqualToConstant:44],

        [sidebar_scroll.topAnchor constraintEqualToAnchor:header.bottomAnchor constant:4],
        [sidebar_scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
        [sidebar_scroll.widthAnchor constraintEqualToConstant:232],
        [sidebar_scroll.bottomAnchor constraintEqualToAnchor:status_label.topAnchor constant:-4],
        [sidebar_stack.topAnchor constraintEqualToAnchor:sidebar_scroll.contentLayoutGuide.topAnchor constant:2],
        [sidebar_stack.bottomAnchor constraintEqualToAnchor:sidebar_scroll.contentLayoutGuide.bottomAnchor constant:-6],
        [sidebar_stack.leadingAnchor constraintEqualToAnchor:sidebar_scroll.contentLayoutGuide.leadingAnchor constant:4],
        [sidebar_stack.trailingAnchor constraintEqualToAnchor:sidebar_scroll.contentLayoutGuide.trailingAnchor constant:-4],
        [sidebar_stack.widthAnchor constraintEqualToAnchor:sidebar_scroll.frameLayoutGuide.widthAnchor constant:-8],

        [content_scroll.topAnchor constraintEqualToAnchor:header.bottomAnchor constant:4],
        [content_scroll.leadingAnchor constraintEqualToAnchor:sidebar_scroll.trailingAnchor constant:8],
        [content_scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-8],
        [content_scroll.bottomAnchor constraintEqualToAnchor:status_label.topAnchor constant:-4],
        [content_stack.topAnchor constraintEqualToAnchor:content_scroll.contentLayoutGuide.topAnchor constant:2],
        [content_stack.bottomAnchor constraintEqualToAnchor:content_scroll.contentLayoutGuide.bottomAnchor constant:-12],
        [content_stack.leadingAnchor constraintEqualToAnchor:content_scroll.contentLayoutGuide.leadingAnchor],
        [content_stack.trailingAnchor constraintEqualToAnchor:content_scroll.contentLayoutGuide.trailingAnchor],
        [content_stack.widthAnchor constraintEqualToAnchor:content_scroll.frameLayoutGuide.widthAnchor],

        [status_label.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:12],
        [status_label.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-12],
        [status_label.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-2],
    ]];

    [self rebuildSidebar];
    [self selectSection:initial_section];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (refresh_timer == nil) {
        refresh_timer = [NSTimer scheduledTimerWithTimeInterval:0.5 target:self selector:@selector(refreshTimerFired:)
                                                      userInfo:nil repeats:YES];
    }
    [self updateMotionStatus];
    [self startScriptIfNeeded];
}

- (void)doneTapped:(UIButton *)sender {
    (void)sender;
    [self closePanel];
}

- (void)showStatus:(NSString *)text error:(BOOL)error {
    if (status_label == nil) return;
    status_label.text = text != nil ? text : @"";
    status_label.textColor = error ? [UIColor systemRedColor] : [UIColor secondaryLabelColor];
    status_label.accessibilityValue = status_label.text;
}

- (void)rebuildSidebar {
    const char *symbols[PC_SETTING_SECTION_COUNT] = {
        "gamecontroller.fill", "gyroscope", "display", "speaker.wave.2.fill", "opticaldisc.fill"
    };

    [sidebar_buttons release];
    sidebar_buttons = [[NSMutableArray alloc] init];
    for (int i = 0; i < PC_SETTING_SECTION_COUNT; i++) {
        const PcSettingSectionDescriptor *desc = pc_settings_section(i);
        UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
        UIButtonConfiguration *config = [UIButtonConfiguration plainButtonConfiguration];
        UIImage *image = [UIImage systemImageNamed:[NSString stringWithUTF8String:symbols[i]]];
        if (image != nil) config.image = image;
        config.imagePadding = 10;
        config.title = desc != NULL ? [NSString stringWithUTF8String:desc->title] : @"";
        config.contentInsets = NSDirectionalEdgeInsetsMake(10, 10, 10, 10);
        config.baseForegroundColor = [UIColor secondaryLabelColor];
        config.titleLineBreakMode = NSLineBreakByTruncatingTail;
        button.configuration = config;
        button.tag = i;
        button.translatesAutoresizingMaskIntoConstraints = NO;
        button.layer.cornerRadius = 10;
        button.backgroundColor = [UIColor clearColor];
        button.accessibilityIdentifier = [NSString stringWithFormat:@"settings-tab-%s",
                                          desc != NULL ? desc->id : "section"];
        [button.heightAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
        [button addTarget:self action:@selector(tabTapped:) forControlEvents:UIControlEventTouchUpInside];
        [sidebar_stack addArrangedSubview:button];
        [sidebar_buttons addObject:button];
    }
}

- (void)updateSidebarSelection {
    for (UIButton *button in sidebar_buttons) {
        BOOL selected = (int)button.tag == current_section;
        UIButtonConfiguration *config = button.configuration;
        config.baseForegroundColor = selected ? [UIColor whiteColor] : [UIColor secondaryLabelColor];
        button.configuration = config;
        button.backgroundColor = selected ? [UIColor colorWithWhite:1.0 alpha:0.13] : [UIColor clearColor];
        button.accessibilityValue = selected ? @"Selected" : nil;
    }
}

- (void)tabTapped:(UIButton *)sender {
    [self selectSection:(int)sender.tag];
}

- (void)selectSection:(int)section {
    if (section < 0 || section >= PC_SETTING_SECTION_COUNT) return;
    @autoreleasepool {
        current_section = section;
        [self updateSidebarSelection];
        [self rebuildContent];
        content_scroll.contentOffset = CGPointZero;
        const PcSettingSectionDescriptor *desc = pc_settings_section(section);
        fprintf(stderr, "pc_game: ios settings: page=%d id=%s title=%s\n", section,
                desc != NULL ? desc->id : "?", desc != NULL ? desc->title : "?");
    }
}

- (UIView *)cardWithStack:(UIStackView *)stack {
    UIView *card = [[[UIView alloc] init] autorelease];

    card.translatesAutoresizingMaskIntoConstraints = NO;
    card.backgroundColor = [UIColor colorWithWhite:1.0 alpha:0.07];
    card.layer.cornerRadius = 12;
    card.layer.borderWidth = 0.5;
    card.layer.borderColor = [[UIColor colorWithWhite:1.0 alpha:0.10] CGColor];
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [card addSubview:stack];
    [NSLayoutConstraint activateConstraints:@[
        [stack.topAnchor constraintEqualToAnchor:card.topAnchor constant:9],
        [stack.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-9],
        [stack.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:12],
        [stack.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-12],
        [card.heightAnchor constraintGreaterThanOrEqualToConstant:44],
    ]];
    return card;
}

- (void)addInfoCardTitle:(NSString *)title body:(NSString *)body identifier:(NSString *)identifier {
    UIStackView *stack = [[[UIStackView alloc] init] autorelease];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 4;
    UILabel *title_label = pc_slabel(title, [UIFont preferredFontForTextStyle:UIFontTextStyleHeadline], [UIColor whiteColor]);
    UILabel *body_label = pc_slabel(body, [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote],
                                    [UIColor secondaryLabelColor]);
    body_label.accessibilityIdentifier = identifier;
    [stack addArrangedSubview:title_label];
    [stack addArrangedSubview:body_label];
    [content_stack addArrangedSubview:[self cardWithStack:stack]];
}

- (void)updateMotionStatus {
    PcMotionConfig mc;
    PcMotionSnapshot snap;
    PcMotionSample sample;
    char status[640];
    const char *reason = pc_ios_motion_status_reason();
    int have_sample;

    if (motion_status_label == nil) return;
    memset(&mc, 0, sizeof(mc));
    memset(&snap, 0, sizeof(snap));
    pc_pad_sdl_motion_state(&mc, &snap);
    have_sample = pc_ios_motion_latest(&sample);
    snprintf(status, sizeof(status),
             "Enabled: %s | mode: %s | sensor: %s (%s)\n"
             "Calibrated: %s | tilt: %.1f / %.1f deg | lift: %.2f g | mask: 0x%04x\n"
             "%s",
             mc.enabled ? "yes" : "no", pc_motion_mode_name(mc.mode),
             pc_ios_motion_available() ? "available" : "unavailable", reason != NULL ? reason : "unknown",
             snap.calibrated ? "yes" : "no", (double)snap.tilt_x_deg, (double)snap.tilt_y_deg,
             (double)snap.lift_g, (unsigned)snap.mask,
             have_sample
                 ? [[NSString stringWithFormat:@"Raw sample: g %.2f,%.2f,%.2f | accel %.2f,%.2f,%.2f | rot %.2f,%.2f,%.2f rad/s",
                     (double)sample.gravity_x, (double)sample.gravity_y, (double)sample.gravity_z,
                     (double)sample.accel_x, (double)sample.accel_y, (double)sample.accel_z,
                     (double)sample.rotation_x, (double)sample.rotation_y, (double)sample.rotation_z] UTF8String]
                 : "Sensor sampling pauses while this panel is open; tap Recenter motion and close to calibrate, or reopen after resume.");
    motion_status_label.text = [NSString stringWithUTF8String:status];
}

- (void)rebuildContent {
    PcSettingSectionDescriptor *desc = (PcSettingSectionDescriptor *)pc_settings_section(current_section);

    motion_status_label = nil;
    while (content_stack.arrangedSubviews.count > 0) {
        UIView *view = content_stack.arrangedSubviews.firstObject;
        [content_stack removeArrangedSubview:view];
        [view removeFromSuperview];
    }
    [targets release];
    targets = [[NSMutableArray alloc] init];

    if (desc != NULL) {
        page_title_label = pc_slabel([NSString stringWithUTF8String:desc->title], [UIFont boldSystemFontOfSize:21],
                                     [UIColor whiteColor]);
        page_subtitle_label = pc_slabel([NSString stringWithUTF8String:desc->subtitle],
                                        [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote],
                                        [UIColor secondaryLabelColor]);
        UIStackView *heading = [[[UIStackView alloc] init] autorelease];
        heading.axis = UILayoutConstraintAxisVertical;
        heading.spacing = 2;
        [heading addArrangedSubview:page_title_label];
        [heading addArrangedSubview:page_subtitle_label];
        [content_stack addArrangedSubview:heading];
    }
    if (current_section == PC_SETTING_SECTION_MOTION) {
        UIStackView *stack = [[[UIStackView alloc] init] autorelease];
        stack.axis = UILayoutConstraintAxisVertical;
        stack.spacing = 4;
        [stack addArrangedSubview:pc_slabel(@"Motion sensor", [UIFont preferredFontForTextStyle:UIFontTextStyleHeadline],
                                            [UIColor whiteColor])];
        motion_status_label = pc_slabel(@"", [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote],
                                        [UIColor secondaryLabelColor]);
        motion_status_label.accessibilityIdentifier = @"settings-motion-status";
        [stack addArrangedSubview:motion_status_label];
        [content_stack addArrangedSubview:[self cardWithStack:stack]];
        [self updateMotionStatus];
    }
    if (current_section == PC_SETTING_SECTION_SYSTEM) {
        const char *disc = settings_config != NULL && settings_config->disc[0] ? settings_config->disc : "(no disc image configured)";
        const char *log = pc_ios_log_tee_path() != NULL ? pc_ios_log_tee_path() : "(console only)";
        NSDictionary *info = [NSBundle mainBundle].infoDictionary;
        NSString *version = info[@"CFBundleShortVersionString"];
        [self addInfoCardTitle:@"Disc image"
                          body:[NSString stringWithUTF8String:disc]
                    identifier:@"settings-disc-info"];
        [self addInfoCardTitle:@"Config file"
                          body:[NSString stringWithUTF8String:settings_config_path[0] ? settings_config_path : "(not attached)"]
                    identifier:@"settings-config-info"];
        [self addInfoCardTitle:@"Diagnostic log"
                          body:[NSString stringWithUTF8String:log]
                    identifier:@"settings-log-info"];
        [self addInfoCardTitle:@"About"
                          body:[NSString stringWithFormat:@"Mega Man Legends PC for iOS %@ — native port; game data is not included.",
                                                          version != nil ? version : @""]
                    identifier:@"settings-about-info"];
    }

    const char *group = NULL;
    for (int i = 0; i < pc_settings_count(); i++) {
        const PcSettingDescriptor *d = pc_settings_at(i);
        if (d == NULL || d->section != current_section) continue;
        if (d->group != NULL && d->group[0] && (group == NULL || strcmp(group, d->group) != 0)) {
            group = d->group;
            UILabel *header = pc_slabel([[NSString stringWithUTF8String:group] uppercaseString],
                                        [UIFont preferredFontForTextStyle:UIFontTextStyleCaption1],
                                        [UIColor colorWithRed:0.55 green:0.72 blue:0.98 alpha:1.0]);
            header.accessibilityTraits = UIAccessibilityTraitHeader;
            [content_stack addArrangedSubview:header];
            [content_stack setCustomSpacing:4 afterView:header];
        }
        [self addRowForDescriptor:d];
    }
}

- (void)addRowForDescriptor:(const PcSettingDescriptor *)d {
    char value[256] = "";
    PcIosSettingTarget *target = [[[PcIosSettingTarget alloc] initWithIndex:(int)(d - pc_settings_at(0)) controller:self]
        autorelease];
    const PcSettingSectionDescriptor *section = pc_settings_section(d->section);
    NSString *identifier = [NSString stringWithFormat:@"settings-%s-%s", section != NULL ? section->id : "x", d->key];

    pc_ios_settings_get_value((int)(d - pc_settings_at(0)), value, sizeof(value));
    [targets addObject:target];

    if (d->kind == PC_SETTING_KIND_ACTION) {
        UIStackView *stack = [[[UIStackView alloc] init] autorelease];
        stack.axis = UILayoutConstraintAxisVertical;
        stack.spacing = 6;
        UIButton *button = pc_sbutton([NSString stringWithUTF8String:d->label], NO);
        button.accessibilityIdentifier = identifier;
        button.accessibilityHint = d->help != NULL ? [NSString stringWithUTF8String:d->help] : nil;
        [button addTarget:target action:@selector(actionTapped:) forControlEvents:UIControlEventTouchUpInside];
        [button.heightAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
        [stack addArrangedSubview:button];
        if (d->help != NULL && d->help[0]) {
            [stack addArrangedSubview:pc_slabel([NSString stringWithUTF8String:d->help],
                                                [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote],
                                                [UIColor secondaryLabelColor])];
        }
        [content_stack addArrangedSubview:[self cardWithStack:stack]];
        return;
    }

    UIStackView *stack = [[[UIStackView alloc] init] autorelease];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 6;
    UILabel *label = pc_slabel([NSString stringWithUTF8String:d->label], [UIFont preferredFontForTextStyle:UIFontTextStyleBody],
                               [UIColor labelColor]);
    label.accessibilityIdentifier = [identifier stringByAppendingString:@"-label"];
    [label setContentHuggingPriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];

    if (d->kind == PC_SETTING_KIND_BOOL) {
        UIStackView *row = [[[UIStackView alloc] init] autorelease];
        row.axis = UILayoutConstraintAxisHorizontal;
        row.alignment = UIStackViewAlignmentCenter;
        row.spacing = 8;
        BOOL on = value[0] == '1' || strcmp(value, "true") == 0;
        UILabel *value_label = pc_slabel(on ? @"On" : @"Off", [UIFont monospacedDigitSystemFontOfSize:14
                                                                                         weight:UIFontWeightMedium],
                                         [UIColor secondaryLabelColor]);
        value_label.accessibilityIdentifier = [identifier stringByAppendingString:@"-value"];
        value_label.textAlignment = NSTextAlignmentRight;
        value_label.accessibilityLabel = label.text;
        [value_label setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
        UISwitch *toggle = [[[UISwitch alloc] init] autorelease];
        toggle.on = on;
        toggle.accessibilityIdentifier = [identifier stringByAppendingString:@"-control"];
        toggle.accessibilityLabel = label.text;
        toggle.accessibilityValue = on ? @"On" : @"Off";
        [toggle addTarget:target action:@selector(switchChanged:) forControlEvents:UIControlEventValueChanged];
        target->value_label = value_label;
        [row addArrangedSubview:label];
        [row addArrangedSubview:value_label];
        [row addArrangedSubview:toggle];
        [stack addArrangedSubview:row];
    } else if (d->kind == PC_SETTING_KIND_ENUM) {
        int current = 0;
        BOOL use_segmented = d->choice_count > 0 && d->choice_count <= 4;
        if (use_segmented && d->choices != NULL) {
            for (int i = 0; i < d->choice_count; i++) {
                if (strcmp(d->choices[i], value) == 0) current = i;
                if (strlen(d->choices[i]) > 8) use_segmented = NO;
            }
        } else {
            use_segmented = NO;
        }
        if (use_segmented) {
            [stack addArrangedSubview:label];
            NSMutableArray *items = [NSMutableArray array];
            for (int i = 0; i < d->choice_count; i++) [items addObject:pc_schoice_title(d->choices[i])];
            UISegmentedControl *control = [[[UISegmentedControl alloc] initWithItems:items] autorelease];
            control.selectedSegmentIndex = current;
            control.apportionsSegmentWidthsByContent = YES;
            control.accessibilityIdentifier = [identifier stringByAppendingString:@"-control"];
            control.accessibilityLabel = label.text;
            control.accessibilityValue = pc_schoice_title(d->choices[current]);
            [control addTarget:target action:@selector(segmentChanged:) forControlEvents:UIControlEventValueChanged];
            [control.heightAnchor constraintGreaterThanOrEqualToConstant:36].active = YES;
            target->segmented = control;
            [stack addArrangedSubview:control];
        } else {
            UIStackView *row = [[[UIStackView alloc] init] autorelease];
            row.axis = UILayoutConstraintAxisHorizontal;
            row.alignment = UIStackViewAlignmentCenter;
            row.spacing = 8;
            UIButton *menu = pc_sbutton(pc_schoice_title(value), NO);
            menu.accessibilityIdentifier = [identifier stringByAppendingString:@"-control"];
            menu.accessibilityLabel = label.text;
            menu.accessibilityValue = pc_schoice_title(value);
            if (@available(iOS 15.0, *)) {
                UIButtonConfiguration *config = menu.configuration;
                config.image = [UIImage systemImageNamed:@"chevron.up.chevron.down"];
                config.imagePlacement = NSDirectionalRectEdgeTrailing;
                config.imagePadding = 6;
                menu.configuration = config;
            }
            [menu.heightAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
            target->menu_button = menu;
            [target refreshMenuWithValue:value];
            [row addArrangedSubview:label];
            [row addArrangedSubview:menu];
            [label setContentCompressionResistancePriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];
            [stack addArrangedSubview:row];
        }
    } else if (d->kind == PC_SETTING_KIND_INT || d->kind == PC_SETTING_KIND_FLOAT) {
        UIStackView *row = [[[UIStackView alloc] init] autorelease];
        row.axis = UILayoutConstraintAxisHorizontal;
        row.alignment = UIStackViewAlignmentCenter;
        row.spacing = 8;
        UILabel *value_label = pc_slabel(@"", [UIFont monospacedDigitSystemFontOfSize:14 weight:UIFontWeightMedium],
                                         [UIColor secondaryLabelColor]);
        value_label.accessibilityIdentifier = [identifier stringByAppendingString:@"-value"];
        value_label.textAlignment = NSTextAlignmentRight;
        value_label.accessibilityLabel = label.text;
        [value_label setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
        [row addArrangedSubview:label];
        [row addArrangedSubview:value_label];
        target->value_label = value_label;
        if (d->kind == PC_SETTING_KIND_INT) {
            int current = atoi(value);
            BOOL bounded = d->min < d->max;
            value_label.text = pc_sint_text(d, current);
            if (bounded) {
                UIStepper *step = [[[UIStepper alloc] init] autorelease];
                step.minimumValue = d->min;
                step.maximumValue = d->max;
                step.stepValue = d->step > 0 ? d->step : 1;
                step.value = current;
                step.accessibilityIdentifier = [identifier stringByAppendingString:@"-stepper"];
                step.accessibilityLabel = label.text;
                [step addTarget:target action:@selector(stepperChanged:) forControlEvents:UIControlEventValueChanged];
                target->stepper = step;
                [row addArrangedSubview:step];
                [stack addArrangedSubview:row];
                UISlider *control = [[[UISlider alloc] init] autorelease];
                control.minimumValue = (float)d->min;
                control.maximumValue = (float)d->max;
                control.value = (float)current;
                control.continuous = YES;
                control.accessibilityIdentifier = [identifier stringByAppendingString:@"-control"];
                control.accessibilityLabel = label.text;
                [control addTarget:target action:@selector(sliderChanged:) forControlEvents:UIControlEventValueChanged];
                [control addTarget:target action:@selector(sliderEnded:) forControlEvents:UIControlEventTouchUpInside |
                                                                                          UIControlEventTouchUpOutside |
                                                                                          UIControlEventTouchCancel];
                [control.heightAnchor constraintGreaterThanOrEqualToConstant:36].active = YES;
                target->slider = control;
                [stack addArrangedSubview:control];
            } else {
                UIStepper *step = [[[UIStepper alloc] init] autorelease];
                step.minimumValue = 0;
                step.maximumValue = 32;
                step.stepValue = d->step > 0 ? d->step : 1;
                step.value = current;
                step.accessibilityIdentifier = [identifier stringByAppendingString:@"-stepper"];
                step.accessibilityLabel = label.text;
                [step addTarget:target action:@selector(stepperChanged:) forControlEvents:UIControlEventValueChanged];
                target->stepper = step;
                [row addArrangedSubview:step];
                [stack addArrangedSubview:row];
            }
        } else {
            float current = (float)atof(value);
            float lo = d->min == 0 && d->max == 0 ? 0.0f : (float)d->min;
            float hi = d->min == 0 && d->max == 0 ? 1.0f : (float)d->max;
            value_label.text = pc_sfloat_text(d, current);
            [stack addArrangedSubview:row];
            UISlider *control = [[[UISlider alloc] init] autorelease];
            control.minimumValue = lo;
            control.maximumValue = hi;
            control.value = current;
            control.continuous = YES;
            control.accessibilityIdentifier = [identifier stringByAppendingString:@"-control"];
            [control addTarget:target action:@selector(sliderChanged:) forControlEvents:UIControlEventValueChanged];
            [control addTarget:target action:@selector(sliderEnded:) forControlEvents:UIControlEventTouchUpInside |
                                                                                      UIControlEventTouchUpOutside |
                                                                                      UIControlEventTouchCancel];
            target->slider = control;
            [stack addArrangedSubview:control];
        }
    } else {
        UIStackView *row = [[[UIStackView alloc] init] autorelease];
        row.axis = UILayoutConstraintAxisHorizontal;
        row.alignment = UIStackViewAlignmentCenter;
        row.spacing = 8;
        UITextField *field = [[[UITextField alloc] init] autorelease];
        field.text = [NSString stringWithUTF8String:value];
        field.borderStyle = UITextBorderStyleRoundedRect;
        field.accessibilityIdentifier = [identifier stringByAppendingString:@"-control"];
        field.accessibilityLabel = label.text;
        [field addTarget:target action:@selector(textEnded:) forControlEvents:UIControlEventEditingDidEnd];
        target->text_field = field;
        [row addArrangedSubview:label];
        [row addArrangedSubview:field];
        [stack addArrangedSubview:row];
    }

    if (d->apply == PC_SETTING_APPLY_RESTART) {
        UILabel *badge = pc_slabel(@"Restart required", [UIFont preferredFontForTextStyle:UIFontTextStyleCaption2],
                                   [UIColor systemOrangeColor]);
        [stack addArrangedSubview:badge];
    }
    if (d->help != NULL && d->help[0]) {
        [stack addArrangedSubview:pc_slabel([NSString stringWithUTF8String:d->help],
                                            [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote],
                                            [UIColor tertiaryLabelColor])];
    }
    [content_stack addArrangedSubview:[self cardWithStack:stack]];
}

- (void)setSetting:(int)index value:(const char *)value saveNow:(BOOL)saveNow {
    const PcSettingDescriptor *d = pc_settings_at(index);
    char old[256] = "";

    if (settings_config == NULL || d == NULL || value == NULL) return;
    if (pc_ios_settings_get_value(index, old, sizeof(old)) == 0 && strcmp(old, value) == 0) {
        return;
    }
    if (pc_settings_set(settings_config, index, value) != 0) {
        [self showStatus:[NSString stringWithFormat:@"Invalid value for %s.%s: %s", d->ini_section, d->key, value]
                   error:YES];
        fprintf(stderr, "pc_game: ios settings: invalid %s.%s=%s\n", d->ini_section, d->key, value);
        return;
    }
    if (settings_host.apply != NULL) {
        if (settings_host.apply(settings_host.user, index) != 0) {
            [self showStatus:[NSString stringWithFormat:@"Could not apply %s.%s", d->ini_section, d->key] error:YES];
        }
    }
    dirty = YES;
    if (d->apply == PC_SETTING_APPLY_RESTART) {
        [self showStatus:@"Saved; restart the app to apply this display/disc setting." error:NO];
    } else {
        [self showStatus:@"Applied live and saved." error:NO];
    }
    if (saveNow) {
        [self saveNow];
    } else {
        [save_timer invalidate];
        save_timer = [NSTimer scheduledTimerWithTimeInterval:0.4 target:self selector:@selector(saveTimerFired:)
                                                    userInfo:nil repeats:NO];
    }
    fprintf(stderr, "pc_game: ios settings: set %s.%s=%s apply=%s enable_host=%d\n",
            d->ini_section, d->key, value, d->apply == PC_SETTING_APPLY_LIVE ? "live" : "restart",
            settings_host.apply != NULL ? 1 : 0);
}

- (void)saveTimerFired:(NSTimer *)timer {
    (void)timer;
    save_timer = nil;
    [self saveNow];
}

- (void)saveNow {
    char err[256] = "";

    [save_timer invalidate];
    save_timer = nil;
    if (!dirty) return;
    if (settings_config == NULL) {
        dirty = NO;
        return;
    }
    if (settings_host.save != NULL) {
        if (settings_host.save(settings_host.user) == 0) {
            dirty = NO;
            fprintf(stderr, "pc_game: ios settings: saved config=%s\n", settings_config_path);
        } else {
            [self showStatus:@"Could not save config.ini" error:YES];
            fprintf(stderr, "pc_game: ios settings: save failed config=%s\n", settings_config_path);
        }
    } else if (settings_config_path[0] != '\0' &&
               pc_settings_save(settings_config_path, settings_config, err, sizeof(err)) == 0) {
        dirty = NO;
        fprintf(stderr, "pc_game: ios settings: saved config=%s\n", settings_config_path);
    } else {
        [self showStatus:@"Could not save config.ini" error:YES];
        fprintf(stderr, "pc_game: ios settings: save failed: %s\n", err[0] ? err : "unattached");
    }
}

- (BOOL)isDirty {
    return dirty;
}

- (void)performActionForIndex:(int)index {
    const PcSettingDescriptor *d = pc_settings_at(index);

    if (d == NULL || d->kind != PC_SETTING_KIND_ACTION) return;
    fprintf(stderr, "pc_game: ios settings: action=%s\n", d->key);
    if (d->action == PC_SETTING_ACTION_RECENTER_MOTION) {
        if (settings_host.recenter_motion != NULL) settings_host.recenter_motion(settings_host.user);
        else {
            pc_ios_motion_recenter();
            pc_pad_sdl_motion_recenter();
        }
        [self showStatus:@"Recenter requested; the neutral pose is captured when the game resumes." error:NO];
    } else if (d->action == PC_SETTING_ACTION_REPLACE_DISC) {
        if (settings_host.replace_disc != NULL) settings_host.replace_disc(settings_host.user);
        else pc_ios_show_replace_menu();
    }
}

- (void)refreshTimerFired:(NSTimer *)timer {
    (void)timer;
    [self updateMotionStatus];
}

- (void)startScriptIfNeeded {
    const char *env;
    const char *delay_env;
    double delay_ms = 350.0;

    if (script_started) return;
    env = getenv("MML_IOS_SETTINGS_SCRIPT");
    if (env == NULL || env[0] == 0) return;
    script_started = YES;
    delay_env = getenv("MML_IOS_SETTINGS_SCRIPT_DELAY_MS");
    if (delay_env != NULL && atof(delay_env) > 0.0) delay_ms = atof(delay_env);
    [script_steps release];
    script_steps = [[NSString stringWithUTF8String:env] componentsSeparatedByString:@";"];
    [script_steps retain];
    script_index = 0;
    script_timer = [NSTimer scheduledTimerWithTimeInterval:delay_ms / 1000.0 target:self
                                                 selector:@selector(scriptTimerFired:) userInfo:nil repeats:YES];
    fprintf(stderr, "pc_game: ios settings: script start steps=%lu delay_ms=%.0f\n",
            (unsigned long)script_steps.count, delay_ms);
}

- (void)scriptTimerFired:(NSTimer *)timer {
    NSString *raw;
    NSString *step;

    (void)timer;
    if (script_index >= script_steps.count) {
        [script_timer invalidate];
        script_timer = nil;
        return;
    }
    raw = script_steps[script_index++];
    step = [raw stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    fprintf(stderr, "pc_game: ios settings: script %lu/%lu %s\n", (unsigned long)script_index,
            (unsigned long)script_steps.count, step.UTF8String);
    if ([step hasPrefix:@"page:"]) {
        NSString *value = [step substringFromIndex:5];
        int section = -1;
        if ([value rangeOfCharacterFromSet:[NSCharacterSet decimalDigitCharacterSet]].location != NSNotFound &&
            value.length > 0 && isdigit((unsigned char)value.UTF8String[0])) {
            section = atoi(value.UTF8String);
        } else {
            for (int i = 0; i < PC_SETTING_SECTION_COUNT; i++) {
                const PcSettingSectionDescriptor *desc = pc_settings_section(i);
                if (desc != NULL && strcmp(desc->id, value.UTF8String) == 0) section = i;
            }
        }
        [self selectSection:section];
    } else if ([step hasPrefix:@"set:"]) {
        NSString *assignment = [step substringFromIndex:4];
        NSRange eq = [assignment rangeOfString:@"="];
        if (eq.location != NSNotFound) {
            NSString *name = [assignment substringToIndex:eq.location];
            NSString *value = [assignment substringFromIndex:eq.location + 1];
            NSRange dot = [name rangeOfString:@"."];
            if (dot.location != NSNotFound) {
                NSString *section = [name substringToIndex:dot.location];
                NSString *key = [name substringFromIndex:dot.location + 1];
                int index = pc_settings_find(section.UTF8String, key.UTF8String);
                if (index >= 0) {
                    [self setSetting:index value:value.UTF8String saveNow:NO];
                    [self rebuildContent];
                    [self saveNow];
                } else {
                    fprintf(stderr, "pc_game: ios settings: script unknown key %s\n", name.UTF8String);
                }
            }
        }
    } else if ([step isEqualToString:@"save"]) {
        [self saveNow];
    } else if ([step isEqualToString:@"recenter"]) {
        int index = pc_settings_action_index(PC_SETTING_ACTION_RECENTER_MOTION);
        if (index >= 0) [self performActionForIndex:index];
    } else if ([step isEqualToString:@"close"]) {
        [script_timer invalidate];
        script_timer = nil;
        [self closePanel];
    } else if ([step isEqualToString:@"done"] || step.length == 0) {
        /* ignore */
    } else {
        fprintf(stderr, "pc_game: ios settings: script unknown step %s\n", step.UTF8String);
    }
}

- (void)closePanel {
    UIViewController *presenter;

    if (closing) return;
    closing = YES;
    [self saveNow];
    [save_timer invalidate];
    save_timer = nil;
    [refresh_timer invalidate];
    refresh_timer = nil;
    [script_timer invalidate];
    script_timer = nil;
    presenter = self.presentingViewController;
    if (presenter == nil) {
        pc_ios_settings_complete_close(self);
    } else {
        PcIosSettingsController *me = self;
        [presenter dismissViewControllerAnimated:YES completion:^{
            pc_ios_settings_complete_close(me);
        }];
    }
}

@end

static void pc_ios_settings_complete_close(PcIosSettingsController *controller) {
    if (settings_controller != controller) return;
    settings_controller = nil;
    settings_open = 0;
    if (settings_button != nil) settings_button.hidden = NO;
    if (touch_overlay_view != nil) pc_ios_touch_overlay_refresh();
    if (settings_host.resume != NULL) settings_host.resume(settings_host.user);
    fprintf(stderr, "pc_game: ios settings: closed\n");
    [controller release];
}

@interface PcIosSettingsButtonTarget : NSObject
- (void)tapped:(UIButton *)sender;
@end

@implementation PcIosSettingsButtonTarget
- (void)tapped:(UIButton *)sender {
    (void)sender;
    pc_ios_settings_open(0);
}
@end

void pc_ios_settings_install_button(void) {
    UIWindow *window;
    UIView *root;

    if (settings_button != nil) return;
    window = pc_key_window();
    root = window != nil ? window.rootViewController.view : nil;
    if (root == nil && touch_overlay_view != nil) root = touch_overlay_view.superview;
    if (root == nil) return;
    settings_button_target = [[PcIosSettingsButtonTarget alloc] init];
    settings_button = [[UIButton buttonWithType:UIButtonTypeSystem] retain];
    settings_button.translatesAutoresizingMaskIntoConstraints = NO;
    UIButtonConfiguration *config = [UIButtonConfiguration filledButtonConfiguration];
    config.image = [UIImage systemImageNamed:@"gearshape.fill"];
    config.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
    config.baseBackgroundColor = [UIColor colorWithWhite:0.05 alpha:0.62];
    config.baseForegroundColor = [UIColor whiteColor];
    config.contentInsets = NSDirectionalEdgeInsetsMake(8, 8, 8, 8);
    settings_button.configuration = config;
    settings_button.accessibilityIdentifier = @"settings-button";
    settings_button.accessibilityLabel = @"Settings";
    settings_button.accessibilityHint = @"Open touch, motion, display, audio and disc settings";
    [settings_button addTarget:settings_button_target action:@selector(tapped:)
              forControlEvents:UIControlEventTouchUpInside];
    [root addSubview:settings_button];
    [NSLayoutConstraint activateConstraints:@[
        [settings_button.widthAnchor constraintGreaterThanOrEqualToConstant:44],
        [settings_button.heightAnchor constraintGreaterThanOrEqualToConstant:44],
        [settings_button.centerXAnchor constraintEqualToAnchor:root.safeAreaLayoutGuide.centerXAnchor],
        [settings_button.bottomAnchor constraintEqualToAnchor:root.safeAreaLayoutGuide.bottomAnchor constant:-6],
    ]];
    settings_button.hidden = settings_open;
}

void pc_ios_settings_open(int section) {
    UIViewController *top;
    PcIosSettingsController *controller;

    if (settings_open || settings_config == NULL) return;
    top = pc_current_top_view_controller();
    if (top == nil || top.view.window == nil) return;
    if (section < 0 || section >= PC_SETTING_SECTION_COUNT) section = 0;
    settings_open = 1;
    if (settings_button != nil) settings_button.hidden = YES;
    if (touch_overlay_view != nil) touch_overlay_view.hidden = YES;
    if (settings_host.pause != NULL) settings_host.pause(settings_host.user);
    controller = [[PcIosSettingsController alloc] initWithSection:section];
    controller.modalPresentationStyle = UIModalPresentationFullScreen;
    controller.modalTransitionStyle = UIModalTransitionStyleCoverVertical;
    settings_controller = controller;
    [top presentViewController:controller animated:YES completion:nil];
    fprintf(stderr, "pc_game: ios settings: open section=%d config=%s\n", section,
            settings_config_path[0] ? settings_config_path : "(none)");
}

void pc_ios_settings_close(void) {
    if (settings_controller != nil) {
        [settings_controller closePanel];
    }
}

int pc_ios_settings_is_open(void) {
    return settings_open;
}

static int pc_ios_settings_section_from_env(const char *text) {
    if (text == NULL || text[0] == 0 || strcmp(text, "0") == 0) return -1;
    if (strcmp(text, "open") == 0) return 0;
    if (isdigit((unsigned char)text[0])) {
        int n = atoi(text);
        return n >= 0 && n < PC_SETTING_SECTION_COUNT ? n : 0;
    }
    for (int i = 0; i < PC_SETTING_SECTION_COUNT; i++) {
        const PcSettingSectionDescriptor *desc = pc_settings_section(i);
        if (desc != NULL && strcmp(desc->id, text) == 0) return i;
    }
    return 0;
}

void pc_ios_settings_attach(PcUserConfig *config, const char *config_path, const PcIosSettingsHost *host) {
    const char *auto_open;

    settings_config = config;
    if (config_path != NULL) snprintf(settings_config_path, sizeof(settings_config_path), "%s", config_path);
    else settings_config_path[0] = '\0';
    memset(&settings_host, 0, sizeof(settings_host));
    if (host != NULL) settings_host = *host;
    pc_ios_settings_install_button();
    auto_open = getenv("MML_IOS_SETTINGS");
    if (auto_open != NULL && auto_open[0] != 0) {
        int section = pc_ios_settings_section_from_env(auto_open);
        if (section >= 0) pc_ios_settings_open(section);
    }
}

void pc_ios_settings_detach(void) {
    if (settings_controller != nil) {
        [settings_controller closePanel];
    }
    settings_config = NULL;
    settings_config_path[0] = '\0';
    memset(&settings_host, 0, sizeof(settings_host));
    if (settings_button != nil) {
        [settings_button removeFromSuperview];
        [settings_button release];
        settings_button = nil;
    }
    [settings_button_target release];
    settings_button_target = nil;
}

void pc_ios_install_replace_gesture(void) {
    static BOOL installed;
    PcIosReplaceGestureTarget *target;
    UILongPressGestureRecognizer *gesture;
    UIWindow *window;
    UIView *view;

    if (installed) {
        return;
    }
    window = pc_key_window();
    if (window == nil || window.rootViewController == nil) {
        return;
    }
    view = window.rootViewController.view;
    if (view == nil) {
        return;
    }
    view.multipleTouchEnabled = YES;
    target = [[PcIosReplaceGestureTarget alloc] init];
    gesture = [[UILongPressGestureRecognizer alloc] initWithTarget:target action:@selector(longPressed:)];
    gesture.numberOfTouchesRequired = 3;
    gesture.minimumPressDuration = 1.0;
    gesture.cancelsTouchesInView = NO;
    [view addGestureRecognizer:gesture];
    /* The target and gesture are owned by the view/static for the app's lifetime. */
    [gesture retain];
    [target retain];
    [gesture release];
    [target release];
    installed = YES;
    fprintf(stderr, "pc_game: ios disc: three-finger long-press replace menu installed\n");
}

#else

/* Desktop Apple builds compile this file through the shared metal source list; keep an inert declaration. */
typedef int pc_ios_runtime_desktop_unused;

#endif
