// language: ObjC++, file: config_json.mm, target: iOS 15+
// JSON <-> Config. The JSON on disk is the single source of truth for class/field names,
// so a game patch means editing this file on-device (Files app), not rebuilding the dylib.
#import <Foundation/Foundation.h>

#include "config_json.hpp"

namespace kipas {

namespace {

NSString* ns(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()]; }
std::string str(id v) { return v ? std::string([[v description] UTF8String]) : std::string(); }

// Raw string literals are const char* — wrapping one in an NSString* initializer is what
// clang was rejecting. Keep the C string, convert once at the use site.
static const char kTemplateRaw[] = R"JSON({
  "_comment": "Class/field names come from Il2CppDumper output (dump.cs). Fill these per game build.",
  "assembly": "Assembly-CSharp.dll",

  "player_namespace": "",
  "player_class": "",
  "player_instance_field": "",

  "ball_namespace": "",
  "ball_class": "",
  "ball_instance_field": "",

  "defender_namespace": "",
  "defender_class": "",

  "dribble_enabled": true,
  "dribble_method": "",
  "dribble_argc": 0,
  "dribble_cooldown_ms": 350,
  "dribble_range": 6.5,

  "magnet_enabled": false,
  "magnet_hold_dist": 1.35,
  "magnet_forward": 0.55,
  "magnet_up": 0.12,

  "rules_enabled": true,
  "rules": [],
  "tick_ms": 50
})JSON";

static NSString* DefaultTemplate(void) { return [NSString stringWithUTF8String:kTemplateRaw]; }

NSString* docs_path() {
    NSArray* dirs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
    return [dirs.firstObject stringByAppendingPathComponent:@"kipas_cheat.json"];
}

}  // namespace

std::string default_config_path() { return docs_path().UTF8String; }

bool load_config(const std::string& path, Config* out) {
    if (!out) return false;
    const std::string target = path.empty() ? default_config_path() : path;
    NSString* p = ns(target);

    if (![[NSFileManager defaultManager] fileExistsAtPath:p]) {
        NSString* tpl = DefaultTemplate();
        [tpl writeToFile:p atomically:YES encoding:NSUTF8StringEncoding error:nil];
        return false;
    }
    NSData* data = [NSData dataWithContentsOfFile:p];
    if (!data) return false;
    NSDictionary* root = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    if (![root isKindOfClass:[NSDictionary class]]) return false;

    Config c;
    c.assembly = str(root[@"assembly"]);
    c.player_namespace = str(root[@"player_namespace"]);
    c.player_class = str(root[@"player_class"]);
    c.player_instance_field = str(root[@"player_instance_field"]);
    c.ball_namespace = str(root[@"ball_namespace"]);
    c.ball_class = str(root[@"ball_class"]);
    c.ball_instance_field = str(root[@"ball_instance_field"]);
    c.defender_namespace = str(root[@"defender_namespace"]);
    c.defender_class = str(root[@"defender_class"]);
    c.dribble_enabled = root[@"dribble_enabled"] ? [root[@"dribble_enabled"] boolValue] : true;
    c.dribble_method = str(root[@"dribble_method"]);
    c.dribble_argc = root[@"dribble_argc"] ? [root[@"dribble_argc"] intValue] : 0;
    c.dribble_cooldown_ms = root[@"dribble_cooldown_ms"] ? [root[@"dribble_cooldown_ms"] intValue] : 350;
    c.dribble_range = root[@"dribble_range"] ? [root[@"dribble_range"] floatValue] : 6.5f;
    c.magnet_enabled = root[@"magnet_enabled"] ? [root[@"magnet_enabled"] boolValue] : false;
    c.magnet_hold_dist = root[@"magnet_hold_dist"] ? [root[@"magnet_hold_dist"] floatValue] : 1.35f;
    c.magnet_forward = root[@"magnet_forward"] ? [root[@"magnet_forward"] floatValue] : 0.55f;
    c.magnet_up = root[@"magnet_up"] ? [root[@"magnet_up"] floatValue] : 0.12f;
    c.rules_enabled = root[@"rules_enabled"] ? [root[@"rules_enabled"] boolValue] : true;
    c.tick_ms = root[@"tick_ms"] ? [root[@"tick_ms"] intValue] : 50;

    c.rules.clear();
    NSArray* rules = root[@"rules"];
    if ([rules isKindOfClass:[NSArray class]]) {
        for (id item in rules) {
            if (![item isKindOfClass:[NSDictionary class]]) continue;
            FieldRule r;
            r.target = str(item[@"target"]);
            r.field = str(item[@"field"]);
            r.type = str(item[@"type"]);
            r.mode = str(item[@"mode"]);
            r.value = item[@"value"] ? [item[@"value"] doubleValue] : 0.0;
            r.enabled = item[@"enabled"] ? [item[@"enabled"] boolValue] : true;
            if (!r.field.empty()) c.rules.push_back(r);
        }
    }

    *out = c;
    return true;
}

bool save_config(const std::string& path, const Config& cfg) {
    const std::string target = path.empty() ? default_config_path() : path;
    NSMutableArray* rules = [NSMutableArray array];
    for (const auto& r : cfg.rules) {
        [rules addObject:@{
            @"target" : ns(r.target),
            @"field" : ns(r.field),
            @"type" : ns(r.type),
            @"mode" : ns(r.mode),
            @"value" : @(r.value),
            @"enabled" : @(r.enabled),
        }];
    }
    NSDictionary* root = @{
        @"assembly" : ns(cfg.assembly),
        @"player_namespace" : ns(cfg.player_namespace),
        @"player_class" : ns(cfg.player_class),
        @"player_instance_field" : ns(cfg.player_instance_field),
        @"ball_namespace" : ns(cfg.ball_namespace),
        @"ball_class" : ns(cfg.ball_class),
        @"ball_instance_field" : ns(cfg.ball_instance_field),
        @"defender_namespace" : ns(cfg.defender_namespace),
        @"defender_class" : ns(cfg.defender_class),
        @"dribble_enabled" : @(cfg.dribble_enabled),
        @"dribble_method" : ns(cfg.dribble_method),
        @"dribble_argc" : @(cfg.dribble_argc),
        @"dribble_cooldown_ms" : @(cfg.dribble_cooldown_ms),
        @"dribble_range" : @(cfg.dribble_range),
        @"magnet_enabled" : @(cfg.magnet_enabled),
        @"magnet_hold_dist" : @(cfg.magnet_hold_dist),
        @"magnet_forward" : @(cfg.magnet_forward),
        @"magnet_up" : @(cfg.magnet_up),
        @"rules_enabled" : @(cfg.rules_enabled),
        @"rules" : rules,
        @"tick_ms" : @(cfg.tick_ms),
    };
    NSData* data = [NSJSONSerialization dataWithJSONObject:root
                                                  options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys
                                                    error:nil];
    if (!data) return false;
    return [data writeToFile:ns(target) atomically:YES];
}

}  // namespace kipas
