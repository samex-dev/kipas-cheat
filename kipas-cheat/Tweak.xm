// language: ObjC++, file: Tweak.xm, target: iOS 15+ (injected dylib into com.kipas.localbeta)
#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>

#include <string>

#include "cheat.hpp"
#include "config_json.hpp"
#include "klog.hpp"
#include "menu.hpp"
#include "probe.hpp"
#include "hook.hpp"

%ctor {
    // Runs at dyld time. Note this target is Glu/C++, not Unity — the bridge in il2cpp_api
    // simply never binds, and that is expected. The menu and the log must work regardless.
    kipas_log("ctor: KipasCheat loaded into %s", NSProcessInfo.processInfo.processName.UTF8String);

    kipas::Config cfg;
    const std::string path = kipas::default_config_path();
    kipas::load_config(path, &cfg);   // writes the template to Documents on first launch
    kipas_log("ctor: config loaded, master=%s", kipas::engine().master() ? "on" : "off");

    kipas::engine().set_config(cfg);
    kipas::engine().start();

    NSNotificationCenter* nc = [NSNotificationCenter defaultCenter];

    // The app comes up through a UIWindowScene, and the scene is not connected yet when this
    // constructor runs — so listen for every plausible "UI is ready" moment and try again.
    [nc addObserverForName:UIApplicationDidFinishLaunchingNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(__unused NSNotification* note) {
                    kipas_log("notify: didFinishLaunching");
                    KipasInstallMenu();
                }];

    [nc addObserverForName:UIApplicationDidBecomeActiveNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(__unused NSNotification* note) {
                    kipas_log("notify: didBecomeActive");
                    KipasInstallMenu();
                }];

    if (@available(iOS 13.0, *)) {
        [nc addObserverForName:UISceneDidActivateNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(__unused NSNotification* note) {
                        kipas_log("notify: sceneDidActivate");
                        KipasInstallMenu();
                    }];
    }

    // Rebind the engine's action-name compare once its image is mapped.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(8 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                       kipas_hook_install();
                   });

    // The engine has its tuning table built by the time the menu is up. Walk memory once and
    // dump what the keys actually look like in this build.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(25 * NSEC_PER_SEC)),
                   dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
                       kipas_probe("auto-25s");
                   });

    for (int i = 1; i <= 10; ++i) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(i * NSEC_PER_SEC)),
                       dispatch_get_main_queue(), ^{
                           KipasInstallMenu();
                       });
    }
}
