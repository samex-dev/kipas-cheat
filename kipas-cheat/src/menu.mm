// language: ObjC++, file: menu.mm, target: iOS 15+ (UIKit overlay inside an injected app)
#import <UIKit/UIKit.h>
#import <QuartzCore/QuartzCore.h>

#include <vector>

#include "menu.hpp"
#include "cheat.hpp"
#include "config_json.hpp"
#include "klog.hpp"
#include "probe.hpp"
#include "hook.hpp"
#include "traits.hpp"

using namespace kipas;

static NSString* kSavedFrameKey = @"kipas.button.frame";

// A full-screen overlay window swallows touches unless it declines them explicitly. hitTest
// returning nil for "the background" is what lets the game keep receiving every touch that is
// not on the K button or the panel.
@interface KipasPassthroughWindow : UIWindow
@end

@implementation KipasPassthroughWindow
- (UIView*)hitTest:(CGPoint)point withEvent:(UIEvent*)event {
    UIView* hit = [super hitTest:point withEvent:event];
    return (hit == self) ? nil : hit;
}
@end

@interface KipasPassthroughView : UIView
@end

@implementation KipasPassthroughView
- (UIView*)hitTest:(CGPoint)point withEvent:(UIEvent*)event {
    UIView* hit = [super hitTest:point withEvent:event];
    return (hit == self) ? nil : hit;
}
@end

@interface KipasMenu : NSObject <UIGestureRecognizerDelegate>
@property (nonatomic, strong) UIWindow* overlay;
@property (nonatomic, strong) UIViewController* root;
@property (nonatomic, strong) UIButton* button;
@property (nonatomic, strong) UIView* panel;
@property (nonatomic, strong) UILabel* statusLabel;
@property (nonatomic, strong) UILabel* speedLabel;
@property (nonatomic, strong) UISwitch* masterSwitch;
@property (nonatomic, strong) UISwitch* magnetSwitch;
@property (nonatomic, strong) UISwitch* dribbleSwitch;
@property (nonatomic, strong) UISwitch* rulesSwitch;
@property (nonatomic, strong) UISwitch* traitsSwitch;
// Doubles as the readout and the control: tap it to cycle the level that gets written.
// A slider would have made the panel taller than the screen, this costs no rows.
@property (nonatomic, strong) UIButton* traitsButton;
@property (nonatomic, assign) int traitLevel;
@property (nonatomic, strong) UISlider* speedSlider;
@property (nonatomic, strong) NSTimer* timer;
@property (nonatomic, assign) BOOL warnedNoScene;
@property (nonatomic, assign) BOOL loggedVisible;

+ (instancetype)shared;
- (void)install;
- (void)ensureVisible;
- (BOOL)attachScene;
- (void)runProbe;
- (void)dumpHooks;
@end

@implementation KipasMenu {
    // C++ container as a plain ivar — a std::vector @property is not worth the compiler fight.
    std::vector<size_t> _speedRuleIndexes;
}

+ (instancetype)shared {
    static KipasMenu* s = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ s = [KipasMenu new]; });
    return s;
}

#pragma mark - setup

- (void)install {
    if (!self.root) {
        kipas_log("menu: install called, scenes=%lu",
                  (unsigned long)UIApplication.sharedApplication.connectedScenes.count);

        self.root = [UIViewController new];
        self.root.view = [[KipasPassthroughView alloc] initWithFrame:UIScreen.mainScreen.bounds];
        self.root.view.backgroundColor = UIColor.clearColor;
        self.root.view.userInteractionEnabled = YES;

        self.overlay = [[KipasPassthroughWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
        self.overlay.windowLevel = UIWindowLevelAlert + 2;
        self.overlay.backgroundColor = UIColor.clearColor;
        self.overlay.rootViewController = self.root;

        [self buildButton];
        [self buildPanel];
        [self refreshFromConfig];

        self.timer = [NSTimer scheduledTimerWithTimeInterval:1.0
                                                      target:self
                                                    selector:@selector(tick:)
                                                    userInfo:nil
                                                     repeats:YES];
    }
    [self ensureVisible];
}

// Attaching the window to a UIWindowScene is what makes it appear at all on iOS 13+. Doing it
// once in a constructor is not enough: at dyld time there is no scene, and the old code
// returned early the moment the window existed, so the button never showed up. Retry instead.
- (BOOL)attachScene {
    if (@available(iOS 13.0, *)) {
        UIWindowScene* active = nil;
        UIWindowScene* any = nil;
        for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
            if (![scene isKindOfClass:[UIWindowScene class]]) continue;
            UIWindowScene* ws = (UIWindowScene*)scene;
            if (!any) any = ws;
            if (ws.activationState == UISceneActivationStateForegroundActive) {
                active = ws;
                break;
            }
        }
        UIWindowScene* pick = active ? active : any;
        if (!pick) return NO;
        if (self.overlay.windowScene != pick) {
            self.overlay.windowScene = pick;
            kipas_log("menu: attached to windowScene (%s)", active ? "foreground-active" : "any");
        }
        return YES;
    }
    return YES;   // iOS 12 and older: a plain UIWindow is enough
}

- (void)ensureVisible {
    if (!self.overlay) return;
    if (![self attachScene]) {
        if (!self.warnedNoScene) {
            self.warnedNoScene = YES;
            kipas_log("menu: no UIWindowScene yet, will keep retrying");
        }
        return;
    }
    if (self.overlay.hidden) self.overlay.hidden = NO;
    self.overlay.windowLevel = UIWindowLevelAlert + 2;
    [self.root.view bringSubviewToFront:self.button];
    if (!self.loggedVisible) {
        self.loggedVisible = YES;
        kipas_log("menu: overlay visible, button centre %.0f,%.0f of %.0fx%.0f",
                  self.button.center.x, self.button.center.y,
                  self.root.view.bounds.size.width, self.root.view.bounds.size.height);
    }
}

- (void)buildButton {
    CGFloat side = 52;
    NSString* savedStr = [[NSUserDefaults standardUserDefaults] stringForKey:kSavedFrameKey];
    CGRect saved = savedStr ? CGRectFromString(savedStr) : CGRectZero;
    CGPoint c = saved.origin.x > 0 ? CGPointMake(saved.origin.x, saved.origin.y)
                                   : CGPointMake(UIScreen.mainScreen.bounds.size.width - side, 140);

    self.button = [UIButton buttonWithType:UIButtonTypeCustom];
    self.button.frame = CGRectMake(c.x - side / 2, c.y - side / 2, side, side);
    self.button.backgroundColor = [UIColor colorWithRed:0.06 green:0.09 blue:0.13 alpha:0.88];
    self.button.layer.cornerRadius = side / 2;
    self.button.layer.borderWidth = 1.5;
    self.button.layer.borderColor = [UIColor colorWithRed:0.20 green:0.85 blue:0.55 alpha:1.0].CGColor;
    self.button.layer.shadowColor = UIColor.blackColor.CGColor;
    self.button.layer.shadowOpacity = 0.45;
    self.button.layer.shadowRadius = 6;
    [self.button setTitle:@"K" forState:UIControlStateNormal];
    [self.button setTitleColor:[UIColor colorWithRed:0.20 green:0.85 blue:0.55 alpha:1.0]
                      forState:UIControlStateNormal];
    self.button.titleLabel.font = [UIFont monospacedSystemFontOfSize:22 weight:UIFontWeightBold];
    [self.button addTarget:self action:@selector(togglePanel) forControlEvents:UIControlEventTouchUpInside];

    UIPanGestureRecognizer* pan = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(drag:)];
    pan.delegate = self;
    [self.button addGestureRecognizer:pan];

    [self.root.view addSubview:self.button];
}

- (UILabel*)label:(NSString*)text size:(CGFloat)size bold:(BOOL)bold {
    UILabel* l = [UILabel new];
    l.text = text;
    l.textColor = UIColor.whiteColor;
    l.font = bold ? [UIFont monospacedSystemFontOfSize:size weight:UIFontWeightBold]
                  : [UIFont monospacedSystemFontOfSize:size weight:UIFontWeightRegular];
    return l;
}

- (UIStackView*)row:(NSString*)title control:(UIView*)control {
    UIStackView* row = [[UIStackView alloc] initWithArrangedSubviews:@[ [self label:title size:12 bold:NO], control ]];
    row.axis = UILayoutConstraintAxisHorizontal;
    row.alignment = UIStackViewAlignmentCenter;
    row.distribution = UIStackViewDistributionEqualSpacing;
    return row;
}

- (void)buildPanel {
    CGFloat w = 288, h = 330;
    self.panel = [[UIView alloc] initWithFrame:CGRectMake(0, 0, w, h)];
    self.panel.center = self.root.view.center;
    self.panel.backgroundColor = [UIColor colorWithRed:0.05 green:0.07 blue:0.10 alpha:0.96];
    self.panel.layer.cornerRadius = 14;
    self.panel.layer.borderWidth = 1;
    self.panel.layer.borderColor = [UIColor colorWithWhite:1.0 alpha:0.12].CGColor;
    self.panel.hidden = YES;

    UIPanGestureRecognizer* pan = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(dragPanel:)];
    [self.panel addGestureRecognizer:pan];

    self.masterSwitch = [UISwitch new];
    self.magnetSwitch = [UISwitch new];
    self.dribbleSwitch = [UISwitch new];
    self.rulesSwitch = [UISwitch new];
    self.traitsSwitch = [UISwitch new];
    self.traitLevel = 5;   // one above what log 7 and log 8 both showed already set
    self.traitsButton = [UIButton buttonWithType:UIButtonTypeSystem];
    self.traitsButton.titleLabel.font = [UIFont monospacedDigitSystemFontOfSize:10 weight:UIFontWeightRegular];
    self.traitsButton.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeft;
    [self.traitsButton setTitleColor:[UIColor colorWithWhite:0.65 alpha:1.0]
                            forState:UIControlStateNormal];
    [self.traitsButton addTarget:self action:@selector(cycleTraitLevel)
                forControlEvents:UIControlEventTouchUpInside];
    [self readoutTraits:NO written:0];
    for (UISwitch* s in @[ self.masterSwitch, self.magnetSwitch, self.dribbleSwitch, self.rulesSwitch, self.traitsSwitch ]) {
        s.onTintColor = [UIColor colorWithRed:0.20 green:0.85 blue:0.55 alpha:1.0];
        [s addTarget:self action:@selector(commit) forControlEvents:UIControlEventValueChanged];
    }
    self.masterSwitch.on = engine().master();

    self.speedSlider = [UISlider new];
    self.speedSlider.minimumValue = 1.0f;
    self.speedSlider.maximumValue = 3.0f;
    self.speedSlider.value = 1.0f;
    self.speedSlider.minimumTrackTintColor = [UIColor colorWithRed:0.20 green:0.85 blue:0.55 alpha:1.0];
    [self.speedSlider.widthAnchor constraintEqualToConstant:120].active = YES;
    [self.speedSlider addTarget:self action:@selector(commit) forControlEvents:UIControlEventTouchUpInside];

    self.speedLabel = [self label:@"x1.00" size:11 bold:YES];
    self.speedLabel.textAlignment = NSTextAlignmentRight;

    self.statusLabel = [self label:@"idle" size:10 bold:NO];
    self.statusLabel.numberOfLines = 3;
    self.statusLabel.textColor = [UIColor colorWithWhite:0.65 alpha:1.0];

    UIButton* probe = [UIButton buttonWithType:UIButtonTypeSystem];
    [probe setTitle:@"probe" forState:UIControlStateNormal];
    [probe addTarget:self action:@selector(runProbe) forControlEvents:UIControlEventTouchUpInside];

    UIButton* hooks = [UIButton buttonWithType:UIButtonTypeSystem];
    [hooks setTitle:@"hooks" forState:UIControlStateNormal];
    [hooks addTarget:self action:@selector(dumpHooks) forControlEvents:UIControlEventTouchUpInside];

    UIButton* close = [UIButton buttonWithType:UIButtonTypeSystem];
    [close setTitle:@"close" forState:UIControlStateNormal];
    [close addTarget:self action:@selector(togglePanel) forControlEvents:UIControlEventTouchUpInside];

    UIButton* reload = [UIButton buttonWithType:UIButtonTypeSystem];
    [reload setTitle:@"reload json" forState:UIControlStateNormal];
    [reload addTarget:self action:@selector(reloadConfig) forControlEvents:UIControlEventTouchUpInside];

    UIStackView* footer = [[UIStackView alloc] initWithArrangedSubviews:@[ probe, hooks, reload, close ]];
    footer.axis = UILayoutConstraintAxisHorizontal;
    footer.distribution = UIStackViewDistributionFillEqually;

    UIStackView* stack = [[UIStackView alloc] initWithArrangedSubviews:@[
        [self label:@"KIPAS FC — benched" size:13 bold:YES],
        [self row:@"master" control:self.masterSwitch],
        [self row:@"ball magnet" control:self.magnetSwitch],
        [self row:@"auto dribble" control:self.dribbleSwitch],
        [self row:@"field rules" control:self.rulesSwitch],
        [self row:@"all traits" control:self.traitsSwitch],
        self.traitsButton,
        [self row:@"speed mult" control:self.speedSlider],
        self.speedLabel,
        self.statusLabel,
        footer,
    ]];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 9;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [self.panel addSubview:stack];

    [NSLayoutConstraint activateConstraints:@[
        [stack.topAnchor constraintEqualToAnchor:self.panel.topAnchor constant:16],
        [stack.leadingAnchor constraintEqualToAnchor:self.panel.leadingAnchor constant:16],
        [stack.trailingAnchor constraintEqualToAnchor:self.panel.trailingAnchor constant:-16],
        [stack.bottomAnchor constraintLessThanOrEqualToAnchor:self.panel.bottomAnchor constant:-16],
    ]];

    [self.root.view addSubview:self.panel];
}

#pragma mark - actions

- (void)togglePanel {
    self.panel.hidden = !self.panel.hidden;
    if (!self.panel.hidden) [self refreshFromConfig];
}

- (void)drag:(UIPanGestureRecognizer*)g {
    CGPoint p = [g translationInView:self.root.view];
    g.view.center = CGPointMake(g.view.center.x + p.x, g.view.center.y + p.y);
    [g setTranslation:CGPointZero inView:self.root.view];
    if (g.state == UIGestureRecognizerStateEnded) {
        [[NSUserDefaults standardUserDefaults] setObject:NSStringFromCGRect(g.view.frame) forKey:kSavedFrameKey];
    }
}

- (void)dragPanel:(UIPanGestureRecognizer*)g {
    CGPoint p = [g translationInView:self.root.view];
    g.view.center = CGPointMake(g.view.center.x + p.x, g.view.center.y + p.y);
    [g setTranslation:CGPointZero inView:self.root.view];
}

- (void)refreshFromConfig {
    Config c = engine().config();
    self.magnetSwitch.on = c.magnet_enabled;
    self.dribbleSwitch.on = c.dribble_enabled;
    self.rulesSwitch.on = c.rules_enabled;
    self.masterSwitch.on = engine().master();

    _speedRuleIndexes.clear();
    float shown = 1.0f;
    for (size_t i = 0; i < c.rules.size(); ++i) {
        if (c.rules[i].mode == "mul") {
            _speedRuleIndexes.push_back(i);
            shown = static_cast<float>(c.rules[i].value);
        }
    }
    self.speedSlider.enabled = !_speedRuleIndexes.empty();
    self.speedSlider.value = shown;
    self.speedLabel.text = [NSString stringWithFormat:@"x%.2f%@", shown,
                            _speedRuleIndexes.empty() ? @"  (no mul rule in json)" : @""];
}

- (void)commit {
    Config c = engine().config();
    c.magnet_enabled = self.magnetSwitch.on;
    c.dribble_enabled = self.dribbleSwitch.on;
    c.rules_enabled = self.rulesSwitch.on;
    float mult = self.speedSlider.value;
    for (size_t idx : _speedRuleIndexes) {
        if (idx < c.rules.size()) c.rules[idx].value = mult;
    }
    engine().set_master(self.masterSwitch.on);
    engine().set_config(c);
    save_config(default_config_path(), c);
    self.speedLabel.text = [NSString stringWithFormat:@"x%.2f", mult];
}

- (void)runProbe {
    // Seconds of memory walking — never on the main queue.
    self.statusLabel.text = @"probing… (result goes to kipas_cheat.log)";
    kipas_hook_install();
    kipas_hook_dump();   // the hook is armed the whole time; dumping here means one tap is enough
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        kipas_probe("menu-button");
    });
}

// The trait readout is also the control (see cycleTraitLevel), so it has to stay on one
// line: target level, how many entries are cached, how many the game let us change.
- (void)readoutTraits:(BOOL)live written:(int)written {
    NSString* t = nil;
    if (!live) {
        t = [NSString stringWithFormat:@"trait lvl %d · off", self.traitLevel];
    } else if (written < 0) {
        t = [NSString stringWithFormat:@"trait lvl %d · sweep %d · %ldMB scanned", self.traitLevel,
                                        kipas_traits_sweeps() + 1, kipas_traits_scanned_mb()];
    } else {
        t = [NSString stringWithFormat:@"trait lvl %d · %d entries · %d written%@", self.traitLevel,
                                        kipas_traits_count(), written,
                                        kipas_traits_contest() >= 4 ? @" (game resets us)" : @""];
    }
    [self.traitsButton setTitle:t forState:UIControlStateNormal];
}

// 4 was already sitting in memory in both log 7 and log 8, which made the v20 write a
// no-op. Cycling lets a match test real changes: 0 should take abilities away, 5+ should
// add them. It writes straight away instead of waiting for the next tick.
- (void)cycleTraitLevel {
    self.traitLevel = (self.traitLevel + 1) % 10;
    const BOOL live = self.traitsSwitch.on && engine().master();
    const int n = live ? kipas_traits_apply(self.traitLevel) : -1;
    [self readoutTraits:live written:n];
}

- (void)dumpHooks {
    kipas_hook_install();          // make sure it is still bound
    kipas_hook_dump();
    self.statusLabel.text = @"hook table written to kipas_cheat.log";
}

- (void)reloadConfig {
    Config c;
    kipas::load_config(default_config_path(), &c);
    engine().set_config(c);
    [self refreshFromConfig];
}

- (void)tick:(NSTimer*)t {
    if (self.overlay.hidden) [self ensureVisible];
    kipas_hook_install();   // lazy binding can overwrite the slot; cheap to re-assert

    // Traits are re-written twice a second while the switch is on: the array is rebuilt
    // between matches, and the game may well overwrite our value, which is exactly the
    // signal that it reads it. The scan itself runs on a background queue (see traits.cpp)
    // — this call only validates and writes.
    if (self.traitsSwitch.on && engine().master()) {
        const int n = kipas_traits_apply(self.traitLevel);
        [self readoutTraits:YES written:n];
    } else {
        [self readoutTraits:NO written:0];
    }

    Engine::Status s = engine().status();


    NSString* state = nil;
    const size_t seen = kipas_hook_distinct();
    if (kipas_probe_running()) {
        state = @"PROBE RUNNING — do not touch, wait";
    } else {
        const long long ms = kipas_probe_last_done_ms();
        if (ms >= 0) {
            state = [NSString stringWithFormat:@"probe DONE (%lld ms) — safe to close", ms];
        }
    }

    if (state) {
        self.statusLabel.text = [NSString stringWithFormat:@"%@\nhook armed · %zu keys · ball:%d", state,
                                                           seen, s.ball_found];
    } else {
        self.statusLabel.text = [NSString stringWithFormat:@"hook armed · %zu keys · ball:%d\nrules:%d %@",
                                 seen, s.ball_found, s.rules_applied,
                                 s.detail.empty() ? @"" : [NSString stringWithUTF8String:s.detail.c_str()]];
    }

    self.button.layer.borderColor = engine().master()
        ? [UIColor colorWithRed:0.20 green:0.85 blue:0.55 alpha:1.0].CGColor
        : [UIColor colorWithWhite:0.55 alpha:1.0].CGColor;
}

@end

void KipasInstallMenu(void) {
    dispatch_async(dispatch_get_main_queue(), ^{
        [[KipasMenu shared] install];
    });
}
