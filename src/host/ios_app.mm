// The iPhone app around the player: SDL's application delegate calls Run, which sets up the folders and starts the game.
// Inside the launcher forest_ios_run is the way in instead, and main is the launcher's.
// Documents (Files app): game/ holds your own copy of The Forest, forest.log the log of the last start.
// The scene set-up follows mafia2-ios (based on mafia2-re by VinTeRuS); its SDL patch puts the window on the scene.
#import <UIKit/UIKit.h>
#import <objc/runtime.h>
#define SDL_MAIN_HANDLED
#include "metalwatch.h"
#include <SDL2/SDL.h>
#include <SDL2/SDL_main.h>
#include <mach/mach.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

#include "win.h"

int ForestMain(int argc, char** argv);  // main.cpp
#include <sys/resource.h>
extern "C" int proc_pid_rusage(int pid, int flavor, rusage_info_t* buffer);
namespace native {
extern std::atomic<uint64_t> g_frames;  // d3d9.cpp
extern std::atomic<float> g_worst_ms;   // graphics.cpp
extern std::atomic<int> g_fps_cap, g_heat, g_measuring;  // d3d9.cpp
void ClientSize(int* w, int* h);
void SetClientSize(int w, int h);
std::string JitStats();  // jit_aot.cpp
// d3d9.cpp: iOS runs no GPU work of an app that is off the screen, so Present waits there.
extern std::mutex g_present_mutex;
extern bool g_surface_gone;
void ApplePumpMainRunLoop() { CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, true); }
bool AppleAppInactive() { std::lock_guard<std::mutex> lock(g_present_mutex); return g_surface_gone; }
}
// The game's window leaves out the Dynamic Island: this many points on both short sides, so turning the phone round changes
// nothing. The picture, the controls and the touches all belong to that window. 0: the whole screen (a switch in the launcher).
static CGFloat g_side = 0;
extern "C" void ForestPlaceWindow(void* window) {  // graphics.cpp, once SDL has made it
    if (g_side <= 0) return;
    UIWindow* w = (__bridge UIWindow*)window;
    void (^place)(void) = ^{
        const CGRect all = w.windowScene.coordinateSpace.bounds, want = CGRectInset(all, g_side, 0);
        if (all.size.width <= all.size.height || CGRectEqualToRect(w.frame, want)) return;
        w.frame = want;
        [w layoutIfNeeded];
        native::Log("app: picture at %.0f,%.0f %.0fx%.0f of %.0fx%.0f points", want.origin.x, want.origin.y, want.size.width, want.size.height, all.size.width, all.size.height);
    };
    place();
    [NSTimer scheduledTimerWithTimeInterval:0.5 repeats:YES block:^(NSTimer*) { place(); }];  // UIKit sizes windows again when the scene changes
}
static std::string g_last_end;
static std::atomic<float> g_battery{-1};
static std::atomic<bool> g_charging{false};
// The statistics panel (a switch in the launcher): a narrow column, renewed once a second. It has a window of its own that
// takes no touches. With room kept free for the Dynamic Island it stands in the free strip on the other side, beside the
// picture; without, over the picture's top middle, as one line.
static void ShowStatistics(UIWindowScene* scene) {
    NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
    if ([d objectForKey:@"statistics"] && ![d boolForKey:@"statistics"] && !getenv("FOREST_MEASURE")) return;
    static UIWindow* window;
    window = [[UIWindow alloc] initWithWindowScene:scene];
    window.windowLevel = UIWindowLevelNormal + 1;
    window.userInteractionEnabled = NO;
    window.backgroundColor = UIColor.clearColor;
    window.rootViewController = [UIViewController new];
    UILabel* label = [UILabel new];
    const bool column = g_side >= 44;
    label.numberOfLines = 0;
    label.textAlignment = NSTextAlignmentCenter;
    label.backgroundColor = [UIColor colorWithWhite:0 alpha:column ? 0 : 0.45];
    label.layer.cornerRadius = 6;
    label.clipsToBounds = YES;
    [window.rootViewController.view addSubview:label];
    window.hidden = NO;
    UIDevice.currentDevice.batteryMonitoringEnabled = YES;
    __block uint64_t frames = native::g_frames;
    __block CFTimeInterval then = CACurrentMediaTime();
    __block unsigned between = ExtraPictures();
    [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer*) {
        const uint64_t n = native::g_frames;
        const CFTimeInterval now = CACurrentMediaTime();
        const double fps = double(n - frames) / (now - then);
        const unsigned extra = ExtraPictures();
        const double shown = fps + double(extra - between) / (now - then);  // with the pictures in between
        between = extra;
        frames = n;
        then = now;
        task_vm_info_data_t vm = {};
        mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
        task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vm), &count);
        int w, h;
        native::ClientSize(&w, &h);
        NSString* heat[] = {@"норма", @"тёплый", @"горячий", @"перегрев"};
        const float battery = UIDevice.currentDevice.batteryLevel;
        NSArray<NSArray<NSString*>*>* rows = @[
            @[@"FPS", [NSString stringWithFormat:@"%.0f", fps]],
            @[@"На экране", [NSString stringWithFormat:@"%.0f", shown]],
            @[@"Кадр", fps > 0 ? [NSString stringWithFormat:@"%.0f мс", 1000 / fps] : @"-"],
            @[@"Худший", [NSString stringWithFormat:@"%.0f мс", native::g_worst_ms.exchange(0)]],
            @[@"Память", [NSString stringWithFormat:@"%.1f ГБ", double(vm.phys_footprint) / (1 << 30)]],
            @[@"Запас", [NSString stringWithFormat:@"%.1f ГБ", double(M2AvailPhysBytes()) / (1 << 30)]],
            @[@"Нагрев", heat[MIN(3, MAX(0, NSProcessInfo.processInfo.thermalState))]],
            @[@"Батарея", battery < 0 ? @"-" : [NSString stringWithFormat:@"%.0f%%", battery * 100]],
            @[@"Картинка", [NSString stringWithFormat:@"%d×%d", w, h]],
            @[@"№ кадра", [NSString stringWithFormat:@"%llu", (unsigned long long)n]]];
        if (const int done = native::g_measuring; done >= 0) rows = [@[@[@"Замер, стой на месте", [NSString stringWithFormat:@"%d%%", done]]] arrayByAddingObjectsFromArray:rows];
        NSMutableAttributedString* text = [NSMutableAttributedString new];
        for (NSArray<NSString*>* row in rows) {
            if (text.length) [text appendAttributedString:[[NSAttributedString alloc] initWithString:column ? @"\n" : @"   "]];
            [text appendAttributedString:[[NSAttributedString alloc] initWithString:[row[0] stringByAppendingString:column ? @"\n" : @" "]
                attributes:@{NSFontAttributeName: [UIFont systemFontOfSize:9], NSForegroundColorAttributeName: [UIColor colorWithWhite:0.6 alpha:1]}]];
            [text appendAttributedString:[[NSAttributedString alloc] initWithString:row[1]
                attributes:@{NSFontAttributeName: [UIFont monospacedDigitSystemFontOfSize:11 weight:UIFontWeightSemibold], NSForegroundColorAttributeName: UIColor.whiteColor}]];
        }
        label.attributedText = text;
        const CGSize all = scene.coordinateSpace.bounds.size;
        CGSize size = [label sizeThatFits:CGSizeMake(column ? g_side : all.width, all.height)];
        if (!column) size.width += 12;
        // LandscapeRight: the island is on the left.
        const CGFloat x = !column ? (all.width - size.width) / 2 : scene.interfaceOrientation == UIInterfaceOrientationLandscapeRight ? all.width - (g_side + size.width) / 2 : (g_side - size.width) / 2;
        label.frame = CGRectMake(x, column ? (all.height - size.height) / 2 : 2, size.width, size.height);
    }];
}
static void OnScreen(bool yes) {
    std::lock_guard<std::mutex> lock(native::g_present_mutex);
    native::g_surface_gone = !yes;
}

@interface SceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow* window;
@end
@implementation SceneDelegate
- (void)sceneWillResignActive:(UIScene*)scene { OnScreen(false); }
- (void)sceneDidBecomeActive:(UIScene*)scene { OnScreen(true); }
@end

[[noreturn]] static void NoGame() {
    native::Log("no game in %s", getenv("FOREST_GAME"));
    UIWindowScene* scene = nil;
    while (!(scene = (UIWindowScene*)UIApplication.sharedApplication.connectedScenes.anyObject)) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, true);
    UIWindow* window = [[UIWindow alloc] initWithWindowScene:scene];
    window.rootViewController = [UIViewController new];
    [window makeKeyAndVisible];
    UIAlertController* a = [UIAlertController alertControllerWithTitle:@"The Forest"
        message:@"Нет файлов игры. Положи TheForest32.exe и папку TheForest32_Data из своей копии в папку game этого приложения и открой его снова.\n\nПорт основан на mafia2-re от VinTeRuS."
        preferredStyle:UIAlertControllerStyleAlert];
    [window.rootViewController presentViewController:a animated:YES completion:nil];
    for (;;) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1, false);
}
// Log, memory and screen; the same for both ways in.
static std::string g_docs;
static void SetUp() {
    g_docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject.fileSystemRepresentation;
    chdir(g_docs.c_str());
    if (!getenv("FOREST_LOG_STDERR")) {
        // how the last game ended, in the new log too: a player sends one file
        if (FILE* f = fopen("forest.log", "r")) {
            fseek(f, 0, SEEK_END);
            fseek(f, std::max(0L, ftell(f) - 6000), SEEK_SET);
            char b[6001]; b[fread(b, 1, 6000, f)] = 0;
            fclose(f);
            g_last_end = b;
        }
        rename("forest.log", "forest-previous.log");
        freopen("forest.log", "w", stderr);
        dup2(fileno(stderr), fileno(stdout));
        setvbuf(stderr, nullptr, _IOLBF, 1 << 14);
        setvbuf(stdout, nullptr, _IOLBF, 1 << 14);
    }
    if (!g_last_end.empty()) {
        const size_t crash = g_last_end.rfind("crash: signal"), last = g_last_end.find_last_of('\n', g_last_end.size() - 2);
        if (crash != std::string::npos) native::Log("app: the last game CRASHED: %s", g_last_end.substr(crash, 1200).c_str());
        else native::Log("app: the last game ended %s; its last line: %s", g_last_end.find("play: closed") != std::string::npos ? "by itself" : g_last_end.find("app: off the screen") != std::string::npos ? "off the screen" : "without a word (stopped by iOS?)",
                         g_last_end.substr(last == std::string::npos ? 0 : last + 1, 300).c_str());
    }
    setenv("FOREST_GRAPHICS", "1", 1);
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
    SDL_SetHint(SDL_HINT_AUDIO_CATEGORY, "playback");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");  // touches belong to ios/controls
    UIApplication.sharedApplication.idleTimerDisabled = YES;
    // When iOS stops an app for its memory, nothing can be written any more: the last of these lines tells.
    std::thread([] {
        double cycles = 0, fast = 0;
        for (uint32_t last = 0;; sleep(5)) {
            const uint32_t frames = uint32_t(native::g_frames.load());
            // A hot phone slows itself down far below what it could hold: fewer frames let it cool.
            const NSInteger heat = NSProcessInfo.processInfo.thermalState;
            native::g_heat = int(heat);
            dispatch_async(dispatch_get_main_queue(), ^{
                UIDevice* phone = UIDevice.currentDevice;
                phone.batteryMonitoringEnabled = YES;
                g_battery = phone.batteryLevel;
                g_charging = phone.batteryState == UIDeviceBatteryStateCharging || phone.batteryState == UIDeviceBatteryStateFull;
            });
            native::g_fps_cap = heat >= NSProcessInfoThermalStateCritical ? 30 : heat >= NSProcessInfoThermalStateSerious ? 40 : 0;
            // How fast the phone lets the port run: billions of cycles a second over all cores, and how many of them on the fast cores.
            rusage_info_v6 use = {};
            proc_pid_rusage(getpid(), RUSAGE_INFO_V6, reinterpret_cast<rusage_info_t*>(&use));
            const double all = double(use.ri_cycles) / 1e9, quick = double(use.ri_pcycles) / 1e9;
            native::Log("state: cpu %.1f GHz in all, %.1f on the fast cores", (all - cycles) / 5, (quick - fast) / 5);
            cycles = all; fast = quick;
            static unsigned was_extra = 0;
            const unsigned extra = ExtraPictures();
            native::Log("state: %u frames, %.1f per second (and %u between them), heat %d of 3, battery %.0f%%%s%s, %llu MiB before the memory limit; %s", frames, (frames - last) / 5.0, extra - was_extra, int(heat), g_battery.load() * 100, g_charging ? " charging" : "", NSProcessInfo.processInfo.lowPowerModeEnabled ? ", low power mode" : "", (unsigned long long)(M2AvailPhysBytes() >> 20), native::JitStats().c_str());
            last = frames;
            was_extra = extra;
        }
    }).detach();
}
static int Play() {
    // The screen's shape at 720 lines; Metal scales the frame to the screen.
    const CGSize px = UIScreen.mainScreen.nativeBounds.size;
    const double scale = UIScreen.mainScreen.nativeScale;
    const double aspect = (MAX(px.width, px.height) - 2 * g_side * scale) / MIN(px.width, px.height);
    const char* lines = getenv("FOREST_LINES");
    const int h = lines ? atoi(lines) : 720, w = int(h * aspect / 8 + 0.5) * 8;
    native::SetClientSize(w, h);
    utsname u = {};
    uname(&u);
    native::Log("app: %s %s, main thread stack %zu KiB, in %s", NSBundle.mainBundle.bundleIdentifier.UTF8String ?: "?",
                [NSBundle.mainBundle.infoDictionary[@"CFBundleShortVersionString"] description].UTF8String ?: "?", pthread_get_stacksize_np(pthread_self()) >> 10, getenv("FOREST_GAME"));
    native::Log("iPhone app: %s, iOS %s, screen %.0fx%.0f, game %dx%d, %llu MiB before the memory limit", u.machine, UIDevice.currentDevice.systemVersion.UTF8String,
                px.width, px.height, w, h, (unsigned long long)(M2AvailPhysBytes() >> 20));
    if (access((std::string(getenv("FOREST_GAME")) + "/TheForest32.exe").c_str(), R_OK) != 0) NoGame();
    std::string sw = std::to_string(w), sh = std::to_string(h);
    const char* args[] = {"forest", "player", "-force-d3d9", "-screen-fullscreen", "0", "-screen-width", sw.c_str(), "-screen-height", sh.c_str()};
    return ForestMain(int(sizeof args / sizeof *args), const_cast<char**>(args));
}
static int Run(int, char**) {  // the app without the launcher: the game is in Documents/game
    SetUp();
    setenv("FOREST_GAME", (g_docs + "/game").c_str(), 0);
    setenv("FOREST_DATA", g_docs.c_str(), 0);
    mkdir((g_docs + "/game").c_str(), 0755);  // so that Files shows where it goes
    return Play();
}

// Every window over the game must be sideways only: iOS asks the topmost one, and a plain view controller (the statistics')
// allows upright as well, which turned the scene and left the game's picture lying in it.
static void SidewaysOnly(UIWindowScene* scene) {
    IMP mask = imp_implementationWithBlock(^UIInterfaceOrientationMask(id) { return UIInterfaceOrientationMaskLandscape; });
    method_setImplementation(class_getInstanceMethod(UIViewController.class, @selector(supportedInterfaceOrientations)), mask);
    for (UIWindow* w in scene.windows) [w.rootViewController setNeedsUpdateOfSupportedInterfaceOrientations];
}
// ---- inside the launcher (ios/launcher), whose SwiftUI app owns the process ----
static void PlayFromLauncher() {
    NSNotificationCenter* n = NSNotificationCenter.defaultCenter;
    [n addObserverForName:UISceneWillDeactivateNotification object:nil queue:nil usingBlock:^(NSNotification*) { OnScreen(false); native::Log("app: off the screen"); }];
    [n addObserverForName:UISceneDidActivateNotification object:nil queue:nil usingBlock:^(NSNotification*) { OnScreen(true); native::Log("app: on the screen"); }];
    [n addObserverForName:UIApplicationDidReceiveMemoryWarningNotification object:nil queue:nil usingBlock:^(NSNotification*) {
        native::Log("app: memory warning, %llu MiB before the limit", (unsigned long long)(M2AvailPhysBytes() >> 20)); }];
    UIWindowScene* scene = nil;
    for (UIScene* s in UIApplication.sharedApplication.connectedScenes) if ([s isKindOfClass:UIWindowScene.class]) scene = (UIWindowScene*)s;
    NSArray<UIWindow*>* before = scene.windows;
    CGFloat upright = 0;
    if (UIInterfaceOrientationIsPortrait(scene.interfaceOrientation)) for (UIWindow* w in before) upright = MAX(upright, w.safeAreaInsets.top);
    if (upright < 40) upright = 0;  // a status bar, no island
    SidewaysOnly(scene);
    [scene requestGeometryUpdateWithPreferences:[[UIWindowSceneGeometryPreferencesIOS alloc] initWithInterfaceOrientations:UIInterfaceOrientationMaskLandscape]
                                   errorHandler:^(NSError* e) { native::Log("app: landscape refused: %s", e.localizedDescription.UTF8String); }];
    for (int i = 0; i < 150 && !UIInterfaceOrientationIsLandscape(scene.interfaceOrientation); ++i) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
    const CGSize size = scene.coordinateSpace.bounds.size;
    native::Log("app: scene %.0fx%.0f points, orientation %ld", size.width, size.height, long(scene.interfaceOrientation));
    // The game draws nothing for a while: say so above its window until frames come, then drop the launcher's window.
    UIWindow* wait = [[UIWindow alloc] initWithWindowScene:scene];
    wait.windowLevel = UIWindowLevelStatusBar + 1;
    wait.userInteractionEnabled = NO;
    UIViewController* page = [UIViewController new];
    page.view.backgroundColor = UIColor.blackColor;
    UILabel* text = [UILabel new];
    text.text = @"Игра загружается. Первый раз это может занять несколько минут.";
    text.textColor = UIColor.lightGrayColor;
    text.font = [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
    text.numberOfLines = 0;
    text.textAlignment = NSTextAlignmentCenter;
    text.translatesAutoresizingMaskIntoConstraints = NO;
    [page.view addSubview:text];
    [NSLayoutConstraint activateConstraints:@[[text.centerXAnchor constraintEqualToAnchor:page.view.centerXAnchor], [text.centerYAnchor constraintEqualToAnchor:page.view.centerYAnchor],
                                              [text.widthAnchor constraintLessThanOrEqualToAnchor:page.view.widthAnchor multiplier:0.8]]];
    wait.rootViewController = page;
    wait.hidden = NO;
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
    // The new window can still say 0 here (seen on the phone inside LiveContainer), so the launcher's windows are asked too,
    // also upright, when the island is at the top. An iPhone with a home indicator has at least 44 points there.
    CGFloat inset = MAX(upright, MAX(wait.safeAreaInsets.left, wait.safeAreaInsets.right));
    for (UIWindow* w in before) inset = MAX(inset, MAX(w.safeAreaInsets.left, w.safeAreaInsets.right));
    const bool guess = inset < 40 && UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPhone && size.width > 2 * size.height;
    if (guess) inset = size.width >= 852 ? 62 : 50;
    const bool whole = [NSUserDefaults.standardUserDefaults boolForKey:@"wholeScreen"];
    g_side = whole ? 0 : inset;
    native::Log("app: %.0f points kept free on both sides (upright %.0f, window %.0f%s%s)", g_side, upright, wait.safeAreaInsets.left, guess ? ", guessed" : "", whole ? ", the launcher's whole screen switch is on" : "");
    __block UIWindow* shown = wait;
    [NSTimer scheduledTimerWithTimeInterval:0.25 repeats:YES block:^(NSTimer* t) {
        if (native::g_frames < 5) return;
        [t invalidate];
        for (UIWindow* w in before) w.hidden = YES;
        shown.hidden = YES;
        shown = nil;
        native::Log("app: the game is on the screen");
        ShowStatistics(scene);
    }];
    SDL_SetMainReady();
    SDL_iPhoneSetEventPump(SDL_TRUE);
    Play();
}
// Called by the launcher's "Play" on the main thread. 0: the game starts on the next turn of the run loop, outside the
// button's action (a timer, as SDL does it: the main queue would stand still under a loop that never returns).
extern "C" __attribute__((used, visibility("default"))) int forest_ios_run(const char* game_folder, const char* save_folder) {
    static bool started = false;
    if (started) return 0;
    if (access((std::string(game_folder) + "/TheForest32.exe").c_str(), R_OK) != 0) return 2;
    started = true;
    setenv("FOREST_GAME", game_folder, 1);
    setenv("FOREST_DATA", save_folder, 1);
    mkdir((std::string(save_folder) + "/native_c").c_str(), 0755);
    SetUp();
    // The launcher's settings screen; a missing key means the balanced value. These two are the port's own, the rest the game's.
    NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
    auto chosen = [&](NSString* key, int other) { return [d objectForKey:key] ? int([d integerForKey:key]) : other; };
    int lines = MIN(1080, MAX(360, chosen(@"gfxLines", 540)));
    // Smart upscaling (upscale.h): 1: drawn at three quarters of the lines, which costs what the lines without it cost; 2: at all of them.
    if (const int up = chosen(@"gfxUpscale", 2); up > 0) {
        setenv("FOREST_UPSCALE", std::to_string(MIN(1320, lines * 3 / 2)).c_str(), 0);
        if (up == 1) lines = MAX(360, lines * 3 / 4);
        setenv("FOREST_UP_AUTO", "1", 0);  // frames before sharpness
    } else {
        setenv("FOREST_EDGES", "1", 0);  // smooth edges by the same gathering, at the size it is drawn
        setenv("FOREST_UP_AUTO", "1", 0);
    }
    setenv("FOREST_LINES", std::to_string(lines).c_str(), 0);
    setenv("MAFIA2RE_FPS_LIMIT", std::to_string(MIN(120, MAX(20, chosen(@"gfxFps", 60)))).c_str(), 0);
    setenv("MAFIA2RE_FPS_STABLE", chosen(@"gfxPace", 1) ? "1" : "0", 0);  // 0: never below the limit by itself, hot or not
    if ([d boolForKey:@"gfxMeasure"]) {  // once: the next start is an ordinary one again
        setenv("FOREST_MEASURE", "1", 1);
        [d removeObjectForKey:@"gfxMeasure"];
    }
    [NSNotificationCenter.defaultCenter addObserverForName:NSProcessInfoThermalStateDidChangeNotification object:nil queue:nil usingBlock:^(NSNotification*) { native::g_heat = int(NSProcessInfo.processInfo.thermalState); }];
    std::string gfx;
    for (NSString* key in @[@"gfxShadows", @"gfxDistance", @"gfxGrass", @"gfxTextures", @"gfxLight", @"gfxEffects", @"gfxPhysics"])
        gfx += (gfx.empty() ? "" : ",") + std::to_string(chosen(key, [key isEqualToString:@"gfxLight"] ? 2 : [key isEqualToString:@"gfxPhysics"] || [key isEqualToString:@"gfxDistance"] ? 0 : 1));
    setenv("FOREST_GFX", gfx.c_str(), 0);
    setenv("FOREST_CHOSEN", [NSString stringWithFormat:@"%@: lines %d, upscale %d, limit %d, pace %d", [d stringForKey:@"gfxPreset"] ?: @"-", chosen(@"gfxLines", 540),
        chosen(@"gfxUpscale", 2), chosen(@"gfxFps", 60), chosen(@"gfxPace", 1)].UTF8String, 1);  // for the log
    [NSTimer scheduledTimerWithTimeInterval:0 repeats:NO block:^(NSTimer*) { PlayFromLauncher(); }];
    return 0;
}
__attribute__((weak)) int main(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "mono")) return ForestMain(argc, argv);  // tests: xcrun simctl spawn, no app around it
    return SDL_UIKitRunApp(argc, argv, Run);
}
