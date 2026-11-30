// shittim-logon / macos / src / lockscreen.mm
//
// The overlay on the macOS lock screen. The real SpineLayer (overlay/src/spine_layer.h)
// drawn through the Metal gpu.h, in a borderless window placed in a SkyLight space at
// absolute level 400 -- above the lock screen (300) -- shown only while the session is
// locked. README.md says why that placement works.
//
// The sequence is the Windows one in full-scene mode:
//   locked        ResetToIdle: the room, the arrival flash bringing its people in
//   key or click  Trigger: reaction, exit flash, the foreground character's entrance
//   Present       the room has faded; only she and the drift are drawn, so the
//                 system's own password field shows through everything else
// Input: while the room covers the screen the window takes clicks (a click wakes);
// in Present it takes them only over her body (head pat) and passes the rest through.
// Her eyes follow the pointer. Keys always go to the password field: the window is
// never key.
//
// The scene is chosen by the Windows overlay's logic, decision for decision
// (config_mac.h: Pick at start and at every lock, Requeue between locks): the next
// room is drawn at random from the period running now (settings.txt, the scenes.txt
// grammar), never the one shown last, once the session has stayed unlocked for 15 s
// (R57) -- a quick relock shows the same room -- and a minute tick keeps it in season.
// The next room is loaded when it is chosen, while nobody is looking, so a lock waits
// on a load only when the season or the file moved since. Music (bgm_mac.h) and the
// voice go quiet while the display sleeps.
//
//   lockscreen [assetDir] [scene] [--scale S] [--ttl seconds]
//     assetDir: omitted, the assets inside the app (BundledAssets) -- how the login item
//               starts it
//     scene: pins one scene (a test); omitted or `auto`, the rotation above
// The log is ~/Library/Logs/ShittimLogon/lockscreen.log, rolling at 1.5 MiB (host.h).
//
// Nothing of ours may stay over the screen when it should not (before release, 11-20):
//   - the unlock is also read from the session every half second, so a lost
//     com.apple.screenIsUnlocked cannot leave the room over the desktop (-heartbeat);
//   - a main thread silent for kStall seconds while the window is up ends the process,
//     and with it the window (watchdog below) -- launchd's KeepAlive starts a new one;
//   - Control+Option+F11 is rescue.h's Ctrl+Alt+F11: off the screen at once, and off
//     until it is enabled again (-rescue, RescuePath).

#include "host.h"
#include "bgm_mac.h"
#include "config_mac.h"
#include "ui_mac.h"
#include "voice_mac.h"
#include "wallpaper_mac.h"
#include "transition_mac.h"

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <QuartzCore/QuartzCore.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/ps/IOPowerSources.h>
#import <IOKit/pwr_mgt/IOPMLib.h>

#include <atomic>
#include <thread>

#include <dlfcn.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>

// ------------------------------------------------------------------ SkyLight

namespace sky {
typedef int32_t (*FMain)();
typedef int32_t (*FCreate)(int32_t, int32_t, int32_t);
typedef int32_t (*FSetLevel)(int32_t, int32_t, int32_t);
typedef int32_t (*FShow)(int32_t, CFArrayRef);
typedef int32_t (*FAdd)(int32_t, int32_t, CFArrayRef, int32_t);
static int32_t cid = 0, space = 0;
static FAdd add = nullptr;
static bool Init() {
    void *h = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/SkyLight", RTLD_NOW);
    if (!h) return false;
    auto m = (FMain)dlsym(h, "SLSMainConnectionID");
    auto c = (FCreate)dlsym(h, "SLSSpaceCreate");
    auto l = (FSetLevel)dlsym(h, "SLSSpaceSetAbsoluteLevel");
    auto s = (FShow)dlsym(h, "SLSShowSpaces");
    add = (FAdd)dlsym(h, "SLSSpaceAddWindowsAndRemoveFromSpaces");
    if (!m || !c || !l || !s || !add) return false;
    cid = m();
    space = c(cid, 1, 0);
    l(cid, space, 400);
    NSArray *a = @[ @(space) ];
    s(cid, (__bridge CFArrayRef)a);
    return true;
}
static void Attach(NSWindow *w) {
    if (!add) return;
    NSArray *a = @[ @((int32_t)w.windowNumber) ];
    add(cid, space, (__bridge CFArrayRef)a, 7);
}
}

static bool SessionLocked() {
    NSDictionary *d = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    return [d[@"CGSSessionScreenIsLocked"] boolValue];
}

// ------------------------------------------------------------------ watchdog
//
// The dead man's switch of the Windows overlay's R97, in its plainest form: the main
// thread stamps `beat` every half second (-heartbeat); a thread that does nothing else
// looks once a second, and while the window is on screen a stamp older than kStall
// ends the process -- no cleanup, nothing of the state machine touched. A hung main
// thread would otherwise leave a frozen frame over the lock screen, and after the
// unlock over the desktop too, taking the clicks; KeepAlive restarts only an exit.
// The clock is CLOCK_UPTIME_RAW, which stands still while the Mac sleeps, so a lid
// closed for an hour is not an hour of silence. Disarmed while the display sleeps
// (nothing is on screen then, and timers may be slowed).
// kStall: a normal lock's longest main-thread task is the scene load, under a second
// (loadScene logs it); eight seconds is far beyond that and still short for somebody
// looking at a frozen screen. Each lock logs its longest gap, to set this from data.
namespace watchdog {
constexpr double kStall = 8.0;
static std::atomic<uint64_t> beat{0};
static std::atomic<bool> armed{false};
inline uint64_t Now() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
inline void Arm(bool on) { beat = Now(); armed = on; }
inline void Start() {
    beat = Now();
    std::thread([] {
        for (;;) {
            sleep(1);
            if (!armed.load()) continue;
            const double gap = double(Now() - beat.load()) / 1e9;
            if (gap < kStall) continue;
            host::Log(L"watchdog: the main thread has been silent for %.1f s with the window on screen -- "
                      L"ending the process so the screen is the system's again", gap);
            _exit(3);
        }
    }).detach();
}
}

// rescue.h's marker: %ProgramData%\ShittimLogon\disabled there, the settings directory
// here (the overlay runs as the person). While it exists the overlay leaves at start
// with 0, so KeepAlive does not bring it back; the settings app shows the switch off
// and deletes it when the switch is turned on again (Distribution.swift).
static NSString *RescuePath() { return [macconfig::Dir() stringByAppendingPathComponent:@"disabled"]; }

static OSStatus OnRescueKey(EventHandlerCallRef, EventRef, void *ctx);

// ------------------------------------------------------------------ views

@interface MetalView : NSView
@end
@implementation MetalView
- (CALayer *)makeBackingLayer { return [CAMetalLayer layer]; }
- (BOOL)wantsUpdateLayer { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }
@end

@interface OverlayWindow : NSWindow
@end
@implementation OverlayWindow
- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }
// The whole screen, always: AppKit may otherwise move a window ordered front so its top
// is below the menu bar, and the frame -- scaled to fit the view -- would be squashed.
- (NSRect)constrainFrameRect:(NSRect)r toScreen:(NSScreen *)s { return r; }
@end

// ------------------------------------------------------------------ the app

static std::string g_dir, g_pinned;
static std::string g_previewUnlock;
// R57: how long the session has to stay unlocked before the next lock may show
// another room.
static constexpr double kRotateAfter = 15.0;
static constexpr NSUInteger kHeldModifierMask =
    NSEventModifierFlagShift | NSEventModifierFlagControl | NSEventModifierFlagOption |
    NSEventModifierFlagCommand | NSEventModifierFlagFunction;
static float g_scale = 1.0f;
static double g_ttl = 0;

@interface App : NSObject <NSApplicationDelegate>
- (void)rescue;       // OnRescueKey, a Carbon callback outside the implementation
@end

@implementation App {
    ID3D11Device *dev;
    ID2D1DeviceContext *d2d;
    std::unique_ptr<SpineLayer> layer;
    OverlayWindow *window;
    MetalView *view;
    CAMetalLayer *metal;
    NSTimer *timer;
    int W, H;                 // render size, pixels
    double pxPerPt;           // render pixels per screen point
    double last;
    bool shown;
    // input
    double lastKey;
    double lastSysKey;        // the same for NX_SYSDEFINED (media keys)
    NSUInteger lastFlags;
    bool lastButton;
    double lockShownAt;
    bool waitLockRelease;
    int frames;
    double fpsT;
    // voice, subtitle, clock
    std::string character;
    macvoice::Run voice;
    macui::Clock clock;
    SubtitleView *subs;
    bool tapArmed;
    float tapX, tapY;
    // settings, and the experimental lock-screen wallpaper
    macconfig::Settings cfg;
    macwall::Swap wall;
    // the scene on screen (or ready for the next lock), and the gap between locks:
    // its generation (a lock ends it), and the minute tick that keeps it in season
    std::string scene;
    uint64_t gapGen;
    NSTimer *seasonTimer;
    // music, and the display asleep under a locked session
    macbgm::Run bgm;
    bool asleep;
    // keep_display_on, while the lock screen is up
    IOPMAssertionID displayHold;
    bool credentialGone;      // credential_scene=false has handed the screen back
    // The geometry the frame is drawn for, checked for the first second of each lock
    // (2026-11-20: the whole screen sometimes stretched sideways for an instant
    // as the room came in).
    NSRect screenFrame;
    int geomFrames;
    std::string geomLast;
    // the heartbeat: the watchdog's stamp, and the unlock read off the session
    dispatch_source_t heart;
    uint64_t heartLast, heartMaxGap;
    bool inLock;              // between -locked and -unlocked
    bool seenLocked;          // the session has said "locked" during this lock
    int unlockedReads;        // ... and "unlocked" this many beats running since
    mactrans::Runner transition;
    bool transitioning;
    bool transitionTried;     // -ensureTransition ran (it is not retried after a failure)
}

// overlay.cpp's VoiceAnchor: the room's speaker while the room is up, else the
// foreground character.
static bool VoiceAnchor(void *ctx, voice::Who who, int *x, int *y, subtitle::Box *face) {
    App *app = (__bridge App *)ctx;
    return [app anchorFor:who x:x y:y face:face];
}

- (bool)anchorFor:(voice::Who)who x:(int *)x y:(int *)y face:(subtitle::Box *)face {
    const SpineLayer &L = *layer;
    POINT p = {};
    RECT f = {};
    const bool roomUp = L.phase != fx::Phase::Present && L.roomFade() > 0.5f;
    const bool speakerIsForeground = (who == voice::Who::CharacterA) == (character == "character_a");
    if (face) *face = subtitle::Box{};
    auto takeFace = [&]() {
        if (face && f.right > f.left) *face = subtitle::Box{ (int)f.left, (int)f.top, (int)f.right, (int)f.bottom };
    };
    if (roomUp && L.RoomAnchorOnScreen(&p, !speakerIsForeground, &f)) { *x = p.x; *y = p.y; takeFace(); return true; }
    if (roomUp && !speakerIsForeground && L.RoomAnchorOnScreen(&p, false, &f)) { *x = p.x; *y = p.y; takeFace(); return true; }
    if (L.SubtitleAnchorOnScreen(&p)) { *x = p.x; *y = p.y; return true; }
    return false;
}

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    NSScreen *screen = NSScreen.mainScreen;
    const double backing = screen.backingScaleFactor;
    W = (int)(screen.frame.size.width * backing * g_scale) & ~1;
    H = (int)(screen.frame.size.height * backing * g_scale) & ~1;
    pxPerPt = backing * g_scale;
    host::Log(L"start pid %d, screen %.0fx%.0f pt @%.0fx, render %dx%d", getpid(),
              screen.frame.size.width, screen.frame.size.height, backing, W, H);

    dev = new ID3D11Device();
    if (!dev->Init()) { host::Log(L"no Metal device"); exit(1); }
    d2d = new ID2D1DeviceContext();
    macwall::Swap::RecoverIfNeeded(host::Log);
    cfg = macconfig::Load(host::Log);
    // wmain's ApplyScenePick: what the queue says, or a draw when it cannot be obeyed.
    const std::string first = g_pinned.empty() ? macconfig::Pick(cfg, host::Log).name : g_pinned;
    if (![self loadScene:first]) exit(1);
    if (!g_previewUnlock.empty() || cfg.unlockAnimation != macconfig::UnlockAnimation::Off)
        [self ensureTransition];

    screenFrame = screen.frame;
    window = [[OverlayWindow alloc] initWithContentRect:screen.frame styleMask:NSWindowStyleMaskBorderless
                                                backing:NSBackingStoreBuffered defer:NO];
    window.opaque = NO;
    window.backgroundColor = NSColor.clearColor;
    window.hasShadow = NO;
    window.canBecomeVisibleWithoutLogin = YES;
    window.level = (NSWindowLevel)(INT32_MAX - 2);
    window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorStationary |
                                NSWindowCollectionBehaviorIgnoresCycle | NSWindowCollectionBehaviorFullScreenAuxiliary;
    view = [[MetalView alloc] initWithFrame:NSMakeRect(0, 0, screen.frame.size.width, screen.frame.size.height)];
    view.wantsLayer = YES;
    window.contentView = view;
    metal = (CAMetalLayer *)view.layer;
    metal.device = dev->dev;
    metal.pixelFormat = MTLPixelFormatBGRA8Unorm;
    metal.framebufferOnly = NO;
    metal.opaque = NO;
    metal.drawableSize = CGSizeMake(W, H);
    metal.contentsScale = pxPerPt;

    subs = [[SubtitleView alloc] initWithFrame:view.bounds];
    subs.pxPerPt = pxPerPt;
    subs.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [view addSubview:subs];
    clock.Init(g_dir);

    if (!sky::Init()) host::Log(L"skylight: symbols missing -- the overlay cannot reach the lock screen");
    [window orderFrontRegardless];
    sky::Attach(window);
    [window orderOut:nil];

    heartLast = watchdog::Now();
    heart = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(heart, dispatch_time(DISPATCH_TIME_NOW, 0), NSEC_PER_SEC / 2, NSEC_PER_SEC / 20);
    __weak App *weakSelf = self;
    dispatch_source_set_event_handler(heart, ^{ [weakSelf heartbeat]; });
    dispatch_resume(heart);
    watchdog::Start();
    [self armRescue];

    NSDistributedNotificationCenter *dnc = NSDistributedNotificationCenter.defaultCenter;
    [dnc addObserver:self selector:@selector(locked) name:@"com.apple.screenIsLocked" object:nil];
    [dnc addObserver:self selector:@selector(unlocked) name:@"com.apple.screenIsUnlocked" object:nil];
    [dnc addObserver:self selector:@selector(appearanceChanged) name:@"AppleInterfaceThemeChangedNotification" object:nil];
    NSNotificationCenter *wnc = NSWorkspace.sharedWorkspace.notificationCenter;
    [wnc addObserver:self selector:@selector(screensSlept) name:NSWorkspaceScreensDidSleepNotification object:nil];
    [wnc addObserver:self selector:@selector(screensWoke) name:NSWorkspaceScreensDidWakeNotification object:nil];
    if (g_ttl > 0) dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(g_ttl * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        host::Log(L"ttl reached, quitting"); [NSApp terminate:nil]; });
    // Started while somebody is using the machine: that is the Windows overlay's park
    // at sign-in, which keeps the queue in season and rotates after 15 s unlocked.
    if (!g_previewUnlock.empty()) {
        [self previewUnlockTransition];
    } else if (SessionLocked()) {
        [self locked];
    } else {
        [self beginGap];
    }
}

// A new layer for `name`, replacing the one there only if it loads. Called at start
// and while the session is unlocked -- the load is the better part of a second and
// nobody is looking at the overlay then.
- (bool)loadScene:(const std::string &)name {
    const double t0 = CACurrentMediaTime();
    auto next = std::make_unique<SpineLayer>();
    std::string who;
    if (!host::ApplyScene(*next, name, who)) return false;
    next->renderScale = cfg.set.renderScale;      // sizes the targets InitGpu makes
    if (!next->Load(g_dir, who, W, H, host::Log)) { host::Log(L"scene: %hs failed to load", name.c_str()); return false; }
    if (!next->InitGpu(dev, dev, d2d, W, H)) { host::Log(L"scene: %hs InitGpu failed", name.c_str()); return false; }
    layer = std::move(next);
    character = who;
    scene = name;
    [self applyLayer];
    host::Log(L"scene: %hs ready in %.0f ms", name.c_str(), (CACurrentMediaTime() - t0) * 1000.0);
    return true;
}

// overlay.cpp ApplyScenePick, the part that lands on the layer: the settings that
// change how she is drawn and where. Run at every lock and on every new layer.
- (void)applyLayer {
    const scenes::Settings &s = cfg.set;
    layer->clockOverCharacter = s.clockOverCharacter;
    layer->fgSuperAuto = s.characterAA == scenes::CharacterAA::Auto;
    layer->fgSuper = scenes::CharacterSuper(s.characterAA, H);
    if (layer->fgOffsetX != s.characterOffsetX || layer->fgOffsetY != s.characterOffsetY) {
        layer->fgOffsetX = s.characterOffsetX;
        layer->fgOffsetY = s.characterOffsetY;
        layer->fgFramed = false;
    }
    layer->driftOn = s.fullscreenFx && s.credentialScene;
    if (!s.headpat) layer->pat.Cancel();
}

// voicerun::Options::From, with the pack resolved to its directory: `factory` is
// assets/voice, anything else assets/voice-<pack>, and a pack with no directory falls
// back to the one that shipped (voicerun::Run::Begin's rule).
- (macvoice::Options)voiceOptions:(std::string *)clipDir {
    const scenes::Settings &s = cfg.set;
    macvoice::Options o;
    o.on = s.voice;
    o.lipsync = s.voiceLipsync;
    o.volume = s.voiceVolume;
    o.subtitles = s.voiceSubtitle;
    o.sceneSubtitles = s.voiceSubtitleScene;
    o.characterSubtitles = s.voiceSubtitleCharacter;
    o.intervalSeconds = s.voiceIdleInterval;
    o.style = s.voiceSubtitleStyle;
    o.language = s.voiceSubtitleLanguage;
    o.device = s.voiceDevice;
    o.deviceFallback = s.voiceDeviceFallback;
    *clipDir = g_dir + "/voice";
    if (scenes::VoicePackIsCustom(s.voicePack)) {
        // The imported pack: its clips as the settings app wrote them (voiceslot.h's
        // slot, as a directory). Missing or empty falls back to the one that shipped.
        const std::string want = std::string(macconfig::Dir().UTF8String) + "/voice-custom";
        NSArray *clips = [NSFileManager.defaultManager contentsOfDirectoryAtPath:[NSString stringWithUTF8String:want.c_str()]
                                                                           error:nil];
        if (clips.count > 1) *clipDir = want;
        else host::Log(L"voice: voice_pack=custom, but nothing has been imported -- using the one that shipped");
    } else if (s.voicePack != scenes::kVoicePackFactory) {
        const std::string want = g_dir + "/voice-" + s.voicePack;
        BOOL dir = NO;
        if ([NSFileManager.defaultManager fileExistsAtPath:[NSString stringWithUTF8String:want.c_str()] isDirectory:&dir] && dir)
            *clipDir = want;
        else
            host::Log(L"voice: no pack called '%hs' here -- using the one that shipped", s.voicePack.c_str());
    }
    return o;
}

// keep_display_on (and keep_display_on_battery): while the lock screen is up the
// display does not go to sleep on its own. Windows holds it with
// SetThreadExecutionState; the Mac's counterpart is a power assertion.
- (void)holdDisplay:(bool)want {
    if (want && !displayHold) {
        const bool battery = [(__bridge NSString *)IOPSGetProvidingPowerSourceType(nullptr)
                                 isEqualToString:@kIOPMBatteryPowerKey];
        if (battery && !cfg.set.keepDisplayOnBattery) {
            host::Log(L"display: keep_display_on -- not on battery (keep_display_on_battery=false)");
            return;
        }
        if (IOPMAssertionCreateWithName(kIOPMAssertPreventUserIdleDisplaySleep, kIOPMAssertionLevelOn,
                                        CFSTR("Shittim Logon: the lock screen is showing"), &displayHold) == kIOReturnSuccess)
            host::Log(L"display: kept on while the lock screen is up%hs", battery ? " (on battery)" : "");
        else
            displayHold = 0;
    } else if (!want && displayHold) {
        IOPMAssertionRelease(displayHold);
        displayHold = 0;
    }
}

// The frame loop's period: frame_rate_limit, or the 120 Hz the loop has always run at
// when it is 0 (Windows: follow the display).
- (void)startTimer {
    [timer invalidate];
    const int limit = cfg.set.frameRateLimit;
    const double period = limit > 0 && limit < 120 ? 1.0 / limit : 1.0 / 120;
    timer = [NSTimer timerWithTimeInterval:period target:self selector:@selector(tick) userInfo:nil repeats:YES];
    [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
}

// sceneconfig::Requeue: `rotate` from the 15-second rotation, not from the minute
// tick. The queue names the room the next lock draws, and this process draws it, so a
// queue that moves is loaded now, while the session is unlocked.
- (void)requeue:(bool)rotate {
    if (!g_pinned.empty()) return;
    cfg = macconfig::Load(nullptr);
    std::string want;
    macconfig::Requeue(cfg, rotate, &want, host::Log);
    if (!want.empty() && want != scene) [self loadScene:want];
}

- (void)appearanceChanged {
    if (shown || transitioning || !g_pinned.empty()) return;
    [self requeue:false];
}

// The transition runner compiles its shaders and loads its splash art once (45-97 ms on
// an M5, measured 2026-11-30), and only for someone who has the unlock transition on: with
// it off the overlay stays 75 MB smaller. Its full-screen targets come and go with each
// transition (transition_mac.h EnsureTargets / Release).
- (void)ensureTransition {
    if (transition.ready || transitionTried) return;
    transitionTried = true;
    const double t0 = CACurrentMediaTime();
    const bool ok = transition.Init(dev, g_dir, W, H, host::Log);
    host::Log(L"trans: init %hs in %.0f ms", ok ? "done" : "FAILED", (CACurrentMediaTime() - t0) * 1000.0);
}

// Between locks: dcomp.h's WaitForLogonDesktop. The season tick at once and every
// minute after; the one rotation once the session has been unlocked for 15 s (R57).
// A lock ends the gap before either fires again.
- (void)beginGap {
    const uint64_t gen = ++gapGen;
    [seasonTimer invalidate];
    [self requeue:false];
    seasonTimer = [NSTimer scheduledTimerWithTimeInterval:60.0 repeats:YES block:^(NSTimer *t) {
        if (gen != self->gapGen || self->shown) return;
        [self requeue:false];
    }];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(kRotateAfter * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        if (gen != self->gapGen || self->shown) return;
        if (!g_pinned.empty()) return;
        host::Log(L"warm: unlocked for %.0f s -- choosing the room for the next screen now (R57)", kRotateAfter);
        [self requeue:true];
    });
}

- (void)previewUnlockTransition {
    const macconfig::UnlockAnimation mode = macconfig::ParseUnlockAnimation(g_previewUnlock, macconfig::UnlockAnimation::Splash);
    if (mode == macconfig::UnlockAnimation::Off) { [NSApp terminate:nil]; return; }

    layer->ResetToIdle();
    layer->updateRoomCamera();
    clock.Configure(cfg.set, macconfig::Dir().UTF8String, host::Log);
    clock.Invalidate();
    if (mode == macconfig::UnlockAnimation::Flash) {
        layer->Trigger();
        for (int s = 0; s < 120 && layer->phase < fx::Phase::Present; s++) {
            layer->Step(0.02f);
            if (layer->phase == fx::Phase::Entering && !layer->enterFlash.active) {
                layer->RenderGpu(dev, dev);
            }
        }
        layer->Step(0.02f);
    }
    layer->uiHasContent = clock.Update(layer->uiRT, host::Log);
    layer->RenderGpu(dev, dev);

    id<MTLTexture> snap = layer->resolveRT.tex ? layer->resolveRT.tex->tex : nil;
    const bool isDay = scenes::Resolve(scene).when == scenes::TimeOfDay::Day;
    const bool ok = (mode == macconfig::UnlockAnimation::Splash)
                        ? transition.BeginUnlockSplash(dev, isDay, snap)
                        : transition.BeginUnlockFlash(dev, layer.get(), character, isDay,
                                                      layer->phase >= fx::Phase::Entering, snap);
    if (!ok) { [NSApp terminate:nil]; return; }

    transitioning = true;
    window.ignoresMouseEvents = YES;
    window.alphaValue = 1;
    [self presentTexture:transition.Render(dev) sync:true];
    sky::Attach(window);
    [window orderFrontRegardless];
    sky::Attach(window);
    heartMaxGap = 0;
    watchdog::Arm(true);
    last = CACurrentMediaTime();
    lastKey = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, kCGEventKeyDown);
    lastSysKey = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, (CGEventType)14);
    lastFlags = NSEvent.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
    [self startTimer];
    host::Log(L"preview: unlock '%hs' started", macconfig::UnlockAnimationText(mode));
}

- (void)finishTransition {
    if (!transitioning) return;
    transitioning = false;
    host::Log(L"transition: finished (longest main-thread gap: %.0f ms)", heartMaxGap / 1e6);
    watchdog::Arm(false);
    [timer invalidate]; timer = nil;
    [self presentTexture:nil sync:true];
    [window orderOut:nil];
    transition.Release();
    if (!g_previewUnlock.empty()) {
        [NSApp terminate:nil];
        return;
    }
    [self beginGap];
}

- (void)locked {
    host::Log(L"LOCKED");
    if (transitioning) {
        transitioning = false;
        transition.Release();
        [timer invalidate]; timer = nil;
    }
    inLock = true;
    seenLocked = SessionLocked();
    unlockedReads = 0;
    gapGen++;
    [seasonTimer invalidate]; seasonTimer = nil;
    cfg = macconfig::Load(host::Log);       // re-read per lock: a change applies on the next one
    // The gate: RepickScene. The room chosen between locks is kept while it is still
    // active; if the clock or the file moved since, Pick chooses again and it is loaded
    // now, which is the one lock that waits. Then it is the room on screen (R91).
    if (g_pinned.empty()) {
        const std::string now = macconfig::Pick(cfg, host::Log, scene).name;
        if (now != scene) [self loadScene:now];
        if (!macconfig::WriteShownScene(scene))
            host::Log(L"scenes: could not record '%hs' as the room on screen", scene.c_str());
    }
    // render_scale sizes the targets: a change is a new layer (Windows rebuilds them).
    if (layer->renderScale != cfg.set.renderScale) {
        host::Log(L"render scale: %.2f (was %.2f)", (double)cfg.set.renderScale, (double)layer->renderScale);
        [self loadScene:scene];
    }
    [self applyLayer];
    if (cfg.set.eyeTracking) host::Log(L"gaze: eye_tracking=true -- her eyes follow the pointer on the password screen");
    if (cfg.set.frameRateLimit > 0) host::Log(L"frame limit: %d fps", cfg.set.frameRateLimit);
    credentialGone = false;
    asleep = false;
    layer->ResetToIdle();
    // The room's camera is worked out in Step(), and this lock's first frame (and the
    // wallpaper still) is drawn before any Step. A layer loaded since the last lock has
    // never stepped, so that frame used scene::Viewport's default -- the authored 16:9
    // world -- squeezed into a 16:10 screen, and the next frame snapped it out: the whole
    // screen seemed to stretch sideways for an instant, on the first lock after a start
    // (2026-11-20). The Windows overlay steps from its first frame on; its own
    // harness calls this after a load too (overlay.cpp).
    layer->updateRoomCamera();
    if (cfg.lockWallpaper) wall.In([self roomStill], host::Log);
    // A fresh run per lock, as the Windows overlay begins one per logon screen: the
    // arrival line plays again when the room's people come in.
    std::string clipDir;
    const macvoice::Options vo = [self voiceOptions:&clipDir];
    voice.Begin(clipDir, scene, vo, H, host::Log);
    // The track is decided here, with the scene (sceneconfig::Pick's settingsOut).
    macbgm::Options bo;
    bo.on = cfg.set.bgm; bo.volume = cfg.set.bgmVolume; bo.duck = cfg.set.bgmDuck;
    bo.track = macconfig::MusicNow(cfg);
    bo.dataDir = macconfig::Dir().UTF8String;
    bo.device = cfg.set.voiceDevice;
    bo.deviceFallback = cfg.set.voiceDeviceFallback;
    bgm.Begin(g_dir, bo, host::Log);
    clock.Configure(cfg.set, macconfig::Dir().UTF8String, host::Log);  // re-read with the rest per lock
    // voice_subtitle_font, for the language the lines are in (subtitlefont.h): the
    // factory face is the subtitle file, or the clock's LINE Seed KR for English.
    {
        const subtitle::Language lang = cfg.set.voiceSubtitleLanguage;
        const std::string factory = g_dir + (subtitle::FactoryFaceFor(lang) == subtitle::FactoryFace::Clock
                                                 ? "/LINESeedKR-Bd.ttf" : "/subtitle-font.ttf");
        const macui::Face f = macui::ResolveFace(cfg.set.voiceSubtitleStyle.font, factory,
                                                 std::string(macconfig::Dir().UTF8String) + "/subtitle-font-custom.ttf",
                                                 false, "subtitle font", host::Log);
        subs.fontFamily = f.name;
        subs.familyName = f.family;
        host::Log(L"ui: subtitle face '%hs' (%hs)", f.name ? f.name.UTF8String : f.family ? f.family.UTF8String : "system",
                  f.label.c_str());
    }
    clock.Invalidate();
    tapArmed = false;
    [subs hidePanel];
    // The first frame of *this* lock goes to the screen before the window does. The
    // layer still holds the last frame of the previous one -- her, in the foreground
    // -- and showing the window first put that on screen for a frame on every lock and
    // every wake (2026-11-19; the Windows overlay's R98 in a new place).
    layer->uiHasContent = clock.Update(layer->uiRT, host::Log);
    [self presentFrame:layer->RenderGpu(dev, dev) sync:true];
    window.ignoresMouseEvents = NO;
    window.alphaValue = 1;
    // Into the level-400 space first, then on screen. Ordered front first, the window
    // spent its first frame in the session's own space -- the one macOS is animating
    // into the lock screen at that moment -- and could be drawn with that space's
    // transition. Attached again afterwards, as before, in case ordering front moved it.
    sky::Attach(window);
    [window orderFrontRegardless];
    sky::Attach(window);
    geomFrames = 0;
    geomLast.clear();
    [self checkGeometry:"show"];
    shown = true;
    heartMaxGap = 0;
    watchdog::Arm(true);
    last = CACurrentMediaTime();
    lastKey = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, kCGEventKeyDown);
    lastSysKey = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, (CGEventType)14);
    lastFlags = NSEvent.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
    lastButton = (NSEvent.pressedMouseButtons & 1) != 0;
    lockShownAt = last;
    waitLockRelease = (lastFlags & kHeldModifierMask) != 0;
    frames = 0; fpsT = last;
    [self startTimer];
    if (cfg.set.keepDisplayOn) [self holdDisplay:true];
    if (cfg.unlockAnimation != macconfig::UnlockAnimation::Off && !transition.ready && !transitionTried) {
        // Switched on since launch: after this frame is on screen, so it is ready by the unlock.
        dispatch_async(dispatch_get_main_queue(), ^{ if (self->inLock) [self ensureTransition]; });
    }
}

- (void)unlocked {
    // Once per lock: the heartbeat may have seen the unlock first.
    if (!inLock) return;
    inLock = false;
    waitLockRelease = false;
    host::Log(L"UNLOCKED (longest main-thread gap while shown: %.0f ms)", heartMaxGap / 1e6);
    [self holdDisplay:false];
    wall.Out(host::Log);
    voice.End();
    [subs hidePanel];
    // An unlock is the room leaving, not the password going in: overlay.cpp's table,
    // "out over 0.5 s".
    bgm.Leave(macbgm::kFadePause, true);

    const bool wantSplash = shown && !asleep && cfg.unlockAnimation == macconfig::UnlockAnimation::Splash;
    const bool wantFlash = shown && !asleep && cfg.unlockAnimation == macconfig::UnlockAnimation::Flash && !credentialGone;
    if (wantSplash || wantFlash) {
        id<MTLTexture> snap = (!credentialGone && layer && layer->resolveRT.tex) ? layer->resolveRT.tex->tex : nil;
        const bool isDay = scenes::Resolve(scene).when == scenes::TimeOfDay::Day;
        bool ok = false;
        if (wantSplash) {
            ok = transition.BeginUnlockSplash(dev, isDay, snap);
        } else {
            const bool isFg = layer && layer->phase >= fx::Phase::Entering;
            ok = transition.BeginUnlockFlash(dev, layer.get(), character, isDay, isFg, snap);
        }
        if (ok) {
            shown = false;
            transitioning = true;
            asleep = false;
            window.ignoresMouseEvents = YES;
            window.alphaValue = 1;
            [self presentTexture:transition.Render(dev) sync:true];
            heartMaxGap = 0;
            watchdog::Arm(true);
            last = CACurrentMediaTime();
            [self startTimer];
            host::Log(L"unlock: playing '%hs' transition", macconfig::UnlockAnimationText(cfg.unlockAnimation));
            return;
        }
    }

    watchdog::Arm(false);
    shown = false;
    transitioning = false;
    transition.Release();
    [timer invalidate]; timer = nil;
    // Leave nothing in the layer for the next lock to show: a transparent frame, on
    // screen, before the window goes.
    [self presentFrame:nullptr sync:true];
    [window orderOut:nil];
    asleep = false;
    [self beginGap];
}

// The display went to sleep under the lock screen: nobody is looking, so nothing
// plays and nothing is drawn (the Windows overlay's R46). The scene stays where it
// was and carries on when the display wakes.
- (void)screensSlept {
    if (transitioning) [self finishTransition];
    if (!shown || asleep) return;
    host::Log(L"display asleep -- quiet");
    asleep = true;
    waitLockRelease = false;
    watchdog::Arm(false);
    voice.FadeOut();
    bgm.Leave(macbgm::kFadePause, false);
    [timer invalidate]; timer = nil;
}

- (void)screensWoke {
    if (!shown || !asleep) return;
    host::Log(L"display awake");
    asleep = false;
    heartLast = watchdog::Now();
    watchdog::Arm(true);
    last = CACurrentMediaTime();
    [self startTimer];
}

// Every half second on the main thread: the watchdog's stamp, and the unlock read off
// the session in case its notification never came. The session must have said
// "locked" during this lock first -- were CGSSessionScreenIsLocked ever missing, this
// would otherwise take the room away a second into every lock -- and then "unlocked"
// on two beats running.
- (void)heartbeat {
    const uint64_t now = watchdog::Now();
    if ((shown || transitioning) && !asleep && now - heartLast > heartMaxGap) heartMaxGap = now - heartLast;
    heartLast = now;
    watchdog::beat = now;
    if (!inLock || !shown) return;
    if (SessionLocked()) { seenLocked = true; unlockedReads = 0; return; }
    if (!seenLocked || ++unlockedReads < 2) return;
    host::Log(L"the session is unlocked but no unlock notification came -- leaving as if it had");
    [self unlocked];
}

// rescue.h's RegisterHotKey, in Carbon: one chord, delivered as one event, which is
// not a hook and sees no other key -- the reason Windows chose it holds here. Control
// rather than Command, as Ctrl there. On a keyboard whose top row is media keys F11
// needs Fn as well (Windows' laptops have the same note).
- (void)armRescue {
    EventTypeSpec spec = { kEventClassKeyboard, kEventHotKeyPressed };
    InstallApplicationEventHandler(&OnRescueKey, 1, &spec, (__bridge void *)self, nullptr);
    EventHotKeyID hid = { 'shtm', 1 };
    EventHotKeyRef ref = nullptr;
    const OSStatus st = RegisterEventHotKey(kVK_F11, controlKey | optionKey, hid, GetApplicationEventTarget(), 0, &ref);
    if (st == noErr) host::Log(L"rescue: Control+Option+F11 armed");
    else host::Log(L"rescue: Control+Option+F11 NOT armed (OSStatus %d)", (int)st);
}

// overlay.cpp's WM_HOTKEY: the screen first, then the marker, then the quit -- the
// person pressing this wants the screen gone, and if the marker cannot be written
// they still get this lock back.
- (void)rescue {
    host::Log(L"rescue: Control+Option+F11 -- taking the overlay off the screen");
    watchdog::Arm(false);
    shown = false;
    transitioning = false;
    transition.Release();
    window.alphaValue = 0;
    [window orderOut:nil];
    NSString *path = RescuePath();
    [NSFileManager.defaultManager createDirectoryAtPath:macconfig::Dir() withIntermediateDirectories:YES attributes:nil error:nil];
    if ([@"Control+Option+F11\n" writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:nil])
        host::Log(L"rescue: wrote %hs -- off until it is enabled again in the settings app", path.UTF8String);
    else
        host::Log(L"rescue: COULD NOT write %hs -- this screen is clear, but the overlay returns when launchd restarts it",
                  path.UTF8String);
    [NSApp terminate:nil];        // exit 0: KeepAlive leaves it be
}

- (void)applicationWillTerminate:(NSNotification *)n { [self holdDisplay:false]; wall.Out(host::Log); bgm.End(0.0f); }

// The scene's empty room at this screen's size, for the experimental lock wallpaper:
// one frame of the freshly reset layer -- the room before its people arrive -- with
// the clock left out. Drawn once per scene and size and kept.
- (std::string)roomStill {
    NSString *name = [NSString stringWithFormat:@"lock-room-%s-%dx%d.png", scene.c_str(), W, H];
    NSString *path = [macconfig::Dir() stringByAppendingPathComponent:name];
    if ([NSFileManager.defaultManager fileExistsAtPath:path]) return path.UTF8String;
    const bool clockWas = layer->uiHasContent;
    layer->uiHasContent = false;
    ID2D1Bitmap1 *bmp = layer->RenderGpu(dev, dev);
    dev->Flush(true);
    layer->uiHasContent = clockWas;
    auto *surf = bmp ? dynamic_cast<ID3D11Texture2D *>(bmp->surface) : nullptr;
    if (!surf) return std::string();
    const int w = layer->resolveRT.w, h = layer->resolveRT.h;
    std::vector<uint8_t> bgra(size_t(w) * h * 4);
    [surf->tex getBytes:bgra.data() bytesPerRow:(NSUInteger)w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
    sl::Image img; img.width = w; img.height = h; img.rgba.resize(bgra.size());
    for (size_t p = 0; p < size_t(w) * h; p++) {
        img.rgba[p * 4 + 0] = bgra[p * 4 + 2];
        img.rgba[p * 4 + 1] = bgra[p * 4 + 1];
        img.rgba[p * 4 + 2] = bgra[p * 4 + 0];
        img.rgba[p * 4 + 3] = 255;           // the room is opaque; a desktop picture has no alpha
    }
    try { sl::savePng(img, path.UTF8String); } catch (const std::exception &) { return std::string(); }
    host::Log(L"wall: baked %hs", path.UTF8String);
    return path.UTF8String;
}

// Hands a finished texture (or nil for a transparent frame) to the screen. With
// `sync` the drawable is presented inside the current Core Animation transaction after
// the GPU has scheduled it, so whatever follows -- showing or hiding the window -- is
// composited with this frame and not the one before it.
- (void)presentTexture:(id<MTLTexture>)tex sync:(bool)sync {
    if (sync) metal.presentsWithTransaction = YES;
    // render_scale: the scene's targets are smaller than the screen (spine_layer.h
    // scaledDim), and Windows' DCompDrawImpl scales the frame into the window. Here the
    // drawable takes the frame's size and the layer's own gravity (resize) scales it up --
    // a 1:1 copy into a screen-sized drawable put it in the top-left corner and left the
    // rest of the drawable as whatever an earlier frame had there.
    if (tex) {
        const CGSize want = CGSizeMake(tex.width, tex.height);
        if (!CGSizeEqualToSize(metal.drawableSize, want)) metal.drawableSize = want;
    }
    id<CAMetalDrawable> drawable = [metal nextDrawable];
    if (drawable) {
        dev->EndEncoder();
        if (tex) {
            id<MTLBlitCommandEncoder> b = [dev->Cmd() blitCommandEncoder];
            [b copyFromTexture:tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                    sourceSize:MTLSizeMake(tex.width, tex.height, 1)
                     toTexture:drawable.texture destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
            [b endEncoding];
        } else {
            MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
            d.colorAttachments[0].texture = drawable.texture;
            d.colorAttachments[0].loadAction = MTLLoadActionClear;
            d.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
            d.colorAttachments[0].storeAction = MTLStoreActionStore;
            [[dev->Cmd() renderCommandEncoderWithDescriptor:d] endEncoding];
        }
        if (!sync) [dev->Cmd() presentDrawable:drawable];
    }
    if (sync) {
        id<MTLCommandBuffer> cmd = dev->Cmd();
        dev->Flush(false);
        [cmd waitUntilScheduled];
        if (drawable) [drawable present];
        [CATransaction flush];
        metal.presentsWithTransaction = NO;
    } else {
        dev->Flush(false);
    }
}

- (void)presentFrame:(ID2D1Bitmap1 *)bmp sync:(bool)sync {
    auto *surf = bmp ? dynamic_cast<ID3D11Texture2D *>(bmp->surface) : nullptr;
    [self presentTexture:(surf ? surf->tex : nil) sync:sync];
}

// Logs the window, view and drawable when they are not what the frame is drawn for --
// once per distinct state, so a stretch somebody sees can be found by its time.
- (void)checkGeometry:(const char *)when {
    const NSRect wf = window.frame;
    const CGSize vb = view.bounds.size, ds = metal.drawableSize;
    const double scr = NSScreen.mainScreen.backingScaleFactor;
    const bool ok = NSEqualRects(wf, screenFrame) && NSEqualSizes(vb, screenFrame.size) &&
                    fabs(ds.width * vb.height - ds.height * vb.width) < 1.0 && fabs(scr * g_scale - pxPerPt) < 0.01;
    char buf[256];
    std::snprintf(buf, sizeof buf, "window %.0f,%.0f %.0fx%.0f view %.0fx%.0f drawable %.0fx%.0f scale %.1f",
                  wf.origin.x, wf.origin.y, wf.size.width, wf.size.height, vb.width, vb.height, ds.width, ds.height, scr);
    if (ok || geomLast == buf) return;
    geomLast = buf;
    host::Log(L"geometry (%hs, frame %d): %hs -- drawn for %.0fx%.0f pt", when, geomFrames, buf,
              screenFrame.size.width, screenFrame.size.height);
}

- (void)tick {
    if (!shown && !transitioning) return;
    const double now = CACurrentMediaTime();
    float dt = (float)(now - last);
    last = now;
    if (dt > 0.1f) dt = 0.1f;

    // Pointer, in render pixels, y down.
    const NSPoint m = NSEvent.mouseLocation;
    const NSRect sf = NSScreen.mainScreen.frame;
    const float px = (float)((m.x - sf.origin.x) * pxPerPt);
    const float py = (float)((sf.origin.y + sf.size.height - m.y) * pxPerPt);
    const bool button = (NSEvent.pressedMouseButtons & 1) != 0;

    // Wake: any key (or new modifier press / CapsLock toggle) or a click while the room is up.
    const double k = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, kCGEventKeyDown);
    // NX_SYSDEFINED: the media keys -- F11 on a laptop's top row without Fn.
    const double sk = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, (CGEventType)14);
    const NSUInteger flags = NSEvent.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
    const bool pressed = k + 0.005 < lastKey || sk + 0.005 < lastSysKey;
    const bool modPressed = ((flags & ~lastFlags) != 0) ||
                            (((flags ^ lastFlags) & NSEventModifierFlagCapsLock) != 0);
    const bool key = k + 0.005 < lastKey || modPressed;
    lastKey = k; lastSysKey = sk; lastFlags = flags;

    // Control+Option+F11 on the lock screen. The Carbon hot key (-armRescue) is armed but
    // never delivered there: loginwindow has the keyboard (measured 2026-11-20:
    // "armed" in the log, the chord pressed on the lock screen, nothing came).
    // Nor can F11 itself be read: without Input Monitoring the keyboard state answers
    // "up" for every key but the modifiers (same day: Control+Option seen down, F11 read
    // up while it was pressed), and that permission is not one to ask of people for a
    // lock screen. What can be read is the modifiers and *that* a key went down. So
    // here the chord is Control+Option held and a key pressed with them -- F11 is the
    // key people are told, any key does it; typing a password never holds both.
    // Only while the room is up on the lock screen: during a click-through transition the
    // person is on the desktop, where Control+Option+<key> is an ordinary shortcut (window
    // managers, VoiceOver) and the hot key itself is delivered (measured 2026-11-30: with
    // this test missing, Control+Option+Right during a click-through transition wrote the
    // marker).
    const NSEventModifierFlags chord = NSEventModifierFlagControl | NSEventModifierFlagOption;
    if (inLock && shown && (flags & chord) == chord && pressed) {
        host::Log(L"rescue: a key with Control+Option on the lock screen (input monitoring %hs)",
                  CGPreflightListenEventAccess() ? "granted" : "not granted");
        [self rescue];
        return;
    }

    if (transitioning) {
        transition.Step(dt);
        if (transition.Finished()) {
            [self finishTransition];
            return;
        }
        if (id<MTLTexture> tex = transition.Render(dev)) [self presentTexture:tex sync:false];
        else dev->Flush(false);
        return;
    }

    if (geomFrames < 120) { geomFrames++; [self checkGeometry:"lock"]; }
    const bool suppressKey = waitLockRelease;
    if (waitLockRelease && ((flags & kHeldModifierMask) == 0 || now - lockShownAt >= 0.8)) {
        waitLockRelease = false;
    }
    const bool wakeKey = key && !suppressKey;
    const bool wakeClick = button && !lastButton;
    if (layer->phase == fx::Phase::Idle && (wakeKey || wakeClick)) {
        host::Log(L"wake: %hs", wakeKey ? "key" : "click");
        layer->Trigger();
    }

    // credential_scene=false: once the room has gone she does not enter, and nothing of
    // ours is drawn over the password screen (overlay.cpp hands the whole monitor back).
    // The voice goes on, as it does on Windows behind the cut window.
    const bool gone = !cfg.set.credentialScene && layer->phase >= fx::Phase::Entering;
    if (gone && !credentialGone) {
        credentialGone = true;
        host::Log(L"input: credential_scene off -- the whole screen is the system's; "
                  L"the character does not enter and nothing of ours is drawn");
        [self presentFrame:nullptr sync:true];
        window.alphaValue = 0;
    }

    // In front of everything until she is present; then only over her.
    const bool present = !gone && layer->phase == fx::Phase::Present;
    const bool overHer = present && layer->IsOverBody(px, py);
    const bool take = !gone && (!present || (cfg.set.headpat && overHer) || layer->pat.patting());
    if (window.ignoresMouseEvents == take) window.ignoresMouseEvents = !take;
    // A tap on her (pressed and released without dragging) is a line from her: the
    // reference's rule, as overlay.cpp keeps it. Checked before PatUpdate so a press
    // that becomes a pat is still seen as a press.
    if (present && !layer->pat.patting()) {
        if (button && !lastButton) {
            tapArmed = layer->IsOverBody(px, py);
            tapX = px; tapY = py;
        } else if (!button && lastButton && tapArmed) {
            const float slop = 0.02f * layer->target.height;
            if (fabsf(px - tapX) <= slop && fabsf(py - tapY) <= slop) {
                host::Log(L"voice: tap at %.0f,%.0f -- she answers", px, py);
                voice.OnTap();
            }
            tapArmed = false;
        }
    } else if (!button) {
        tapArmed = false;
    }
    // eye_tracking (off by default, as on Windows) and headpat (on by default).
    layer->GazeUpdate(cfg.set.eyeTracking, present, px, py);
    if (present && cfg.set.headpat) layer->PatUpdate(button, true, px, py);
    lastButton = button;

    // The voice, before the step that poses her, as VoiceStep does.
    macvoice::Frame vf;
    vf.phase = layer->phase;
    vf.onStage = layer->arrive.onStage();
    vf.anchor = VoiceAnchor;
    vf.anchorCtx = (__bridge void *)self;
    vf.stage = subtitle::Box{ 0, 0, layer->target.width, layer->target.height };
    voice.Step(dt, vf);
    if (const char *want = voice.expression()) layer->SetExpression(want);
    lipsync::Pose pose;
    const bool talking = voice.mouth(dt, &pose);
    layer->SetMouth(talking, pose);
    bgm.Step(true, voice.speaking());       // the tick runs only while the room is heard

    // The clock, inside the room.
    layer->uiHasContent = clock.Update(layer->uiRT, host::Log);

    layer->Step(dt);

    if (gone) {                              // nothing of ours on screen
        [subs hidePanel];
        dev->Flush(false);
        return;
    }

    // The subtitle, over everything.
    if (voice.subtitleUp() && voice.placement().visible && voice.text()) {
        const std::vector<uint32_t> cps = subtitle::Decode(voice.text());
        const int n = std::min((int)cps.size(), voice.visibleChars());
        NSMutableString *visibleText = [NSMutableString new];
        for (int i = 0; i < n; i++) {
            const uint32_t cp = cps[(size_t)i];
            [visibleText appendString:[[NSString alloc] initWithBytes:&cp length:4 encoding:NSUTF32LittleEndianStringEncoding]];
        }
        [subs showPanel:voice.placement().panel text:visibleText fontPx:voice.solved().fontPx topAlign:voice.solved().topAlign
                  alpha:voice.alpha() style:voice.style()];
    } else {
        [subs hidePanel];
    }
    ID2D1Bitmap1 *bmp = layer->RenderGpu(dev, dev);
    if (bmp) [self presentFrame:bmp sync:false];
    else dev->Flush(false);

    frames++;
    if (now - fpsT >= 2.0) {
        host::Log(L"fps %.1f phase %d take %d batches %d triangles %d", frames / (now - fpsT), (int)layer->phase,
                  (int)take, (int)layer->lastBatches, (int)layer->lastTriangles);
        frames = 0; fpsT = now;
    }
}
@end

// Where the assets are when none is named: the app's own Resources/assets, or -- the
// overlay is a helper inside Shittim Logon.app (Contents/Library/LoginItems) -- the
// containing app's.
static std::string BundledAssets() {
    NSString *own = NSBundle.mainBundle.bundlePath;
    for (NSString *dir in @[ [own stringByAppendingPathComponent:@"Contents/Resources/assets"],
                             [own stringByAppendingPathComponent:@"../../../Resources/assets"] ]) {
        BOOL isDir = NO;
        if ([NSFileManager.defaultManager fileExistsAtPath:dir isDirectory:&isDir] && isDir)
            return dir.stringByStandardizingPath.UTF8String;
    }
    return "";
}

static OSStatus OnRescueKey(EventHandlerCallRef, EventRef, void *ctx) {
    [(__bridge App *)ctx rescue];
    return noErr;
}

// One overlay per session, as instance.h is on Windows: the login item and somebody
// opening the helper by hand would otherwise put two windows over the lock screen.
// The lock is the kernel's, so a crash releases it.
static bool OnlyInstance() {
    NSString *dir = macconfig::Dir();
    [NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    const int fd = open([dir stringByAppendingPathComponent:@"lockscreen.lock"].fileSystemRepresentation,
                        O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    return fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0;   // held until the process ends
}

int main(int argc, char **argv) {
    @autoreleasepool {
        int i = 1;
        if (argc > 1 && std::strncmp(argv[1], "--", 2) != 0) { g_dir = argv[1]; i = 2; }
        else g_dir = BundledAssets();
        if (i < argc && std::strncmp(argv[i], "--", 2) != 0) {
            if (std::strcmp(argv[i], "auto") != 0) g_pinned = argv[i];
            i++;
        }
        for (; i < argc; i++) {
            if (!std::strcmp(argv[i], "--scale") && i + 1 < argc) g_scale = std::atof(argv[++i]);
            else if (!std::strcmp(argv[i], "--ttl") && i + 1 < argc) g_ttl = std::atof(argv[++i]);
            else if (!std::strcmp(argv[i], "--preview-unlock") && i + 1 < argc) g_previewUnlock = argv[++i];
        }
        setlocale(LC_ALL, "en_US.UTF-8");
        host::OpenLog(host::DefaultLogPath());
        if (g_dir.empty()) {
            host::Log(L"no assets: neither named nor inside the app");
            std::fprintf(stderr, "usage: lockscreen [assetDir] [scene|auto] [--scale S] [--ttl s]\n");
            return 2;
        }
        // Exit 0: the login item's KeepAlive restarts only a failure, and this is not one.
        if ([NSFileManager.defaultManager fileExistsAtPath:RescuePath()]) {
            host::Log(L"rescue: %hs exists (Control+Option+F11) -- staying off until it is enabled again",
                      RescuePath().UTF8String);
            return 0;
        }
        if (!OnlyInstance()) { host::Log(L"another overlay is running in this session -- leaving"); return 0; }
        // Turning it off (the settings app unregisters the login item) is a SIGTERM from
        // launchd: put the desktop picture back and stop the music the way quitting does.
        signal(SIGTERM, SIG_IGN);
        static dispatch_source_t term = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0, dispatch_get_main_queue());
        dispatch_source_set_event_handler(term, ^{ host::Log(L"SIGTERM -- quitting"); [NSApp terminate:nil]; });
        dispatch_resume(term);
        NSApplication *app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyAccessory;
        App *d = [App new];
        app.delegate = d;
        [app run];
    }
    return 0;
}
