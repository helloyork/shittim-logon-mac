// shittim-logon / macos / src / config_mac.h
//
// The Mac's settings file, until there is a settings app:
//
//     ~/Library/Application Support/ShittimLogon/settings.txt
//
// The grammar of scenes.txt on Windows (render/src/scenes.h): `key=value` per line,
// `#` starts a comment, `[06:00 白天]` opens a period and `+day_1` under it switches a
// scene on for that period. The period half is parsed by the shared code
// (scenes::ParsePeriods) so the choice is the Windows one, arithmetic and all.
//
// Written with its defaults and their descriptions the first time it is missing. A
// file written by an older build gets the blocks it does not have appended -- the
// Windows overlay's LateSettings rule, decided the same way: by whether the *key* is
// set on a line of its own, never by whether its name appears in a comment
// (on Windows, a key named in a description once blocked its own append). Descriptions
// follow the project's rule for user-facing text: written, not colloquial.

#pragma once

#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>

#include "../../render/src/scenes.h"
#include "defaults_mac.h"

#include <algorithm>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

namespace macconfig {

enum class SceneSchedule {
    Periods,
    Appearance,
};

enum class UnlockAnimation {
    Off,
    Flash,
    Splash,
};

struct AppearanceSlot {
    std::vector<std::string> scenes;
    std::string music;
};

struct Settings {
    // EXPERIMENTAL, off by default. While the screen is locked the desktop picture is
    // the scene's empty room, so the password screen shows the same room the overlay
    // fades out of. See macos/README.md for what it costs.
    bool lockWallpaper = false;
    UnlockAnimation unlockAnimation = UnlockAnimation::Splash;
    SceneSchedule sceneSchedule = SceneSchedule::Periods;
    AppearanceSlot lightAppearance;
    AppearanceSlot darkAppearance;
    // Everything else the file says, read by the Windows parser itself
    // (scenes::ParseSettings), so `bgm`, `bgm_volume`, `bgm_duck` and `bgm_track` take
    // the values and fall back to the defaults exactly as scenes.txt does. Settings the
    // Mac does not act on are parsed and ignored.
    scenes::Settings set;
    // The day's periods and the scenes each one offers.
    std::vector<scenes::Period> periods;
};

inline SceneSchedule ParseSceneSchedule(const std::string &v, SceneSchedule def = SceneSchedule::Periods) {
    if (v == "appearance" || v == "system") return SceneSchedule::Appearance;
    if (v == "periods" || v == "time" || v == "schedule") return SceneSchedule::Periods;
    return def;
}
inline const char *SceneScheduleText(SceneSchedule m) {
    return m == SceneSchedule::Appearance ? "appearance" : "periods";
}

inline UnlockAnimation ParseUnlockAnimation(const std::string &v, UnlockAnimation def = UnlockAnimation::Splash) {
    if (v == "off" || v == "none" || v == "false" || v == "0") return UnlockAnimation::Off;
    if (v == "flash" || v == "dissolve") return UnlockAnimation::Flash;
    if (v == "splash" || v == "shittim") return UnlockAnimation::Splash;
    return def;
}
inline const char *UnlockAnimationText(UnlockAnimation m) {
    switch (m) {
    case UnlockAnimation::Off: return "off";
    case UnlockAnimation::Flash: return "flash";
    case UnlockAnimation::Splash: return "splash";
    }
    return "splash";
}

inline std::vector<std::string> ParseSceneList(const std::string &v) {
    std::vector<std::string> out;
    for (const std::string &item : scenes::TrackList(v)) {
        if (std::find(out.begin(), out.end(), item) == out.end()) out.push_back(item);
    }
    return out;
}
inline std::string JoinSceneList(const std::vector<std::string> &names) {
    return scenes::JoinTracks(names);
}

inline bool SystemIsDark() {
    if (const char *e = getenv("SHITTIM_APPEARANCE"); e && *e) {
        std::string s = scenes::trim(e);
        for (char &c : s) c = (char)std::tolower((unsigned char)c);
        if (s == "dark") return true;
        if (s == "light") return false;
    }
    CFPreferencesSynchronize(kCFPreferencesAnyApplication, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
    CFPropertyListRef val = CFPreferencesCopyValue(CFSTR("AppleInterfaceStyle"), kCFPreferencesAnyApplication,
                                                   kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
    bool dark = false;
    if (val) {
        if (CFGetTypeID(val) == CFStringGetTypeID()) {
            dark = CFStringCompare((CFStringRef)val, CFSTR("Dark"), kCFCompareCaseInsensitive) == kCFCompareEqualTo;
        }
        CFRelease(val);
    }
    return dark;
}

// SHITTIM_SETTINGS_DIR moves the whole directory -- for the settings app's offscreen
// screenshots, which must never touch the person's own file (a Windows test
// harness once did).
inline NSString *Dir() {
    if (const char *e = getenv("SHITTIM_SETTINGS_DIR"); e && *e) return [NSString stringWithUTF8String:e];
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/ShittimLogon"];
}
inline NSString *Path() { return [Dir() stringByAppendingPathComponent:@"settings.txt"]; }

inline std::string HeadText() {
    return "# Shittim Logon for macOS 设置\n"
           "# 每行一项，格式为 键=值；以 # 开头的行为说明。修改后在下次锁定屏幕时生效。\n";
}

// The Windows file's period note and factory blocks (sceneconfig.h PeriodNote,
// DefaultText): day and night, each with all of its own scenes switched on.
inline std::string PeriodText() {
    std::string s =
        "\n"
        "# ---- 时段与场景 -------------------------------------------------------\n"
        "#\n"
        "# 每个时段以一行 [开始时间 名称] 开始，名称可省略。时段自开始时间起，\n"
        "# 延续至下一个时段的开始时间；最后一个时段延续至第一个时段的开始时间。\n"
        "# 时段数量不限。\n"
        "#\n"
        "# 时段内行首的 '+' 表示该场景在此时段启用，每次锁定屏幕时从中选择一个，\n"
        "# 且不与上一次显示的场景相同。解锁不足 15 秒即再次锁定时，沿用上一次的场景。\n"
        "#\n"
        "# 时段与场景本身的昼夜无关：在白天的时段中启用 night_* 场景，显示的仍是\n"
        "# 夜晚的房间与光照。\n"
        "#\n"
        "# 当前时段没有已启用的场景时，从所有时段的场景中选择；所有时段均未启用\n"
        "# 任何场景时使用 night_1。\n";
    s += "\n[" + scenes::ClockTimeText(scenes::kNightEndDefault) + " 白天]\n";
    for (const scenes::Entryv &e : scenes::Table())
        if (e.when == scenes::TimeOfDay::Day) s += std::string("+") + e.name + "\n";
    s += "\n[" + scenes::ClockTimeText(scenes::kNightStartDefault) + " 夜晚]\n";
    for (const scenes::Entryv &e : scenes::Table())
        if (e.when == scenes::TimeOfDay::Night) s += std::string("+") + e.name + "\n";
    return s;
}

inline bool ParseBool(const std::string &v, bool def) {
    if (v == "true" || v == "1" || v == "on" || v == "yes") return true;
    if (v == "false" || v == "0" || v == "off" || v == "no") return false;
    return def;
}

inline void ParseMacSettings(const std::string &text, Settings &s) {
    std::string line;
    for (size_t i = 0; i <= text.size(); i++) {
        if (i != text.size() && text[i] != '\n') { line.push_back(text[i]); continue; }
        const std::string t = scenes::trim(line);
        line.clear();
        if (t.empty() || t[0] == '#') continue;
        if (scenes::ParsePeriodHead(t, nullptr, nullptr)) continue;
        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string k = scenes::trim(t.substr(0, eq));
        for (char &c : k) c = (char)std::tolower((unsigned char)c);
        const std::string rawVal = scenes::trim(t.substr(eq + 1));
        std::string lowVal = rawVal;
        for (char &c : lowVal) c = (char)std::tolower((unsigned char)c);
        if (k == "experimental_lock_wallpaper") s.lockWallpaper = ParseBool(lowVal, s.lockWallpaper);
        else if (k == "unlock_animation") s.unlockAnimation = ParseUnlockAnimation(lowVal, s.unlockAnimation);
        else if (k == "scene_schedule") s.sceneSchedule = ParseSceneSchedule(lowVal, s.sceneSchedule);
        else if (k == "appearance_light_scenes") s.lightAppearance.scenes = ParseSceneList(rawVal);
        else if (k == "appearance_dark_scenes") s.darkAppearance.scenes = ParseSceneList(rawVal);
        else if (k == "appearance_light_music")
            s.lightAppearance.music = rawVal.empty() ? std::string() : scenes::ParseBgmTracks(rawVal, std::string());
        else if (k == "appearance_dark_music")
            s.darkAppearance.music = rawVal.empty() ? std::string() : scenes::ParseBgmTracks(rawVal, std::string());
    }
}

inline Settings Load(void (*log)(const wchar_t *, ...)) {
    Settings s;
    NSFileManager *fm = NSFileManager.defaultManager;
    if (![fm fileExistsAtPath:Path()]) {
        [fm createDirectoryAtPath:Dir() withIntermediateDirectories:YES attributes:nil error:nil];
        std::string text = HeadText();
        for (const auto &kv : Blocks()) text += kv.second;
        text += PeriodText();
        [[NSString stringWithUTF8String:text.c_str()] writeToFile:Path() atomically:YES encoding:NSUTF8StringEncoding error:nil];
        if (log) log(L"config: wrote defaults to %hs", Path().UTF8String);
    }
    NSString *text = [NSString stringWithContentsOfFile:Path() encoding:NSUTF8StringEncoding error:nil] ?: @"";

    // The keys the file sets, wherever they are -- scenes::ParseSettings reads a setting
    // on any line, and settingsfile.h appends one the file lacks at the end, below the
    // last period -- and whether there is a period at all. `music` is a period's own.
    std::set<std::string> keys;
    bool anyPeriod = false;
    for (NSString *raw in [text componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
        const std::string line = scenes::trim(raw.UTF8String);
        if (line.empty() || line[0] == '#') continue;
        if (scenes::ParsePeriodHead(line, nullptr, nullptr)) { anyPeriod = true; continue; }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = scenes::trim(line.substr(0, eq));
        for (char &c : k) c = (char)std::tolower((unsigned char)c);
        keys.insert(k);
    }

    // The paragraphs of the keys an older file does not set (defaults_mac.h), in front
    // of its first period so the file keeps its settings above its periods; the factory
    // periods at the end of a file with none.
    std::string add;
    int added = 0;
    for (const auto &kv : Blocks())
        if (!keys.count(kv.first)) { add += kv.second; added++; }
    if (!add.empty() || !anyPeriod) {
        std::string body = text.UTF8String;
        if (!add.empty()) {
            size_t at = std::string::npos;
            size_t pos = 0;
            while (pos <= body.size()) {
                const size_t nl = body.find('\n', pos);
                const std::string line = body.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
                if (scenes::ParsePeriodHead(line, nullptr, nullptr)) { at = pos; break; }
                if (nl == std::string::npos) break;
                pos = nl + 1;
            }
            if (!body.empty() && body.back() != '\n') body += "\n";
            if (at == std::string::npos) body += add;
            else body.insert(at, add.substr(1) + "\n");
        }
        if (!anyPeriod) {
            if (!body.empty() && body.back() != '\n') body += "\n";
            body += PeriodText();
        }
        [[NSString stringWithUTF8String:body.c_str()] writeToFile:Path() atomically:YES encoding:NSUTF8StringEncoding error:nil];
        if (log) log(L"config: added %d setting(s) this file did not have yet%hs", added, anyPeriod ? "" : ", and the periods");
        text = [NSString stringWithUTF8String:body.c_str()];
    }

    ParseMacSettings(text.UTF8String, s);
    s.set = scenes::ParseSettings(text.UTF8String);
    s.periods = scenes::ParsePeriods(text.UTF8String);
    if (log) log(L"config: schedule=%hs unlock_animation=%hs experimental_lock_wallpaper=%hs bgm=%hs volume %d duck %d track '%hs', %d period(s)",
                 SceneScheduleText(s.sceneSchedule), UnlockAnimationText(s.unlockAnimation),
                 s.lockWallpaper ? "true" : "false",
                 s.set.bgm ? "true" : "false", s.set.bgmVolume, s.set.bgmDuck, s.set.bgmTrack.c_str(),
                 (int)s.periods.size());
    return s;
}

// ------------------------------------------------------------------ the scene
//
// The Windows overlay's rotation, decision for decision (overlay/src/sceneconfig.h
// Pick, Requeue, ChooseScene; dcomp.h WaitForLogonDesktop). Only the plumbing differs:
// on Windows the screen and the gap between screens are two processes, here they are
// one, so the two files they talk through are kept anyway -- that is what makes a
// restart of this app behave like a fresh Windows process.
//
//   next-scene    the room the next screen will draw (Windows: the queue)
//   shown-scene   the room the last screen drew (R91)
//
// Windows' `lock_background` (R63) is about the picture Windows bakes for its own
// credential screen and has no Mac counterpart; it is treated as off, which is
// Windows' default.

inline NSString *NextPath() { return [Dir() stringByAppendingPathComponent:@"next-scene"]; }
inline NSString *ShownPath() { return [Dir() stringByAppendingPathComponent:@"shown-scene"]; }
inline std::string ReadName(NSString *path) {
    NSString *t = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil];
    return t ? scenes::trim(t.UTF8String) : std::string();
}
inline bool WriteName(NSString *path, const std::string &name) {
    [NSFileManager.defaultManager createDirectoryAtPath:Dir() withIntermediateDirectories:YES attributes:nil error:nil];
    return [[NSString stringWithUTF8String:name.c_str()] writeToFile:path atomically:YES
                                                            encoding:NSUTF8StringEncoding error:nil];
}
inline std::string ReadNextScene() { return ReadName(NextPath()); }
inline bool WriteNextScene(const std::string &n) { return WriteName(NextPath(), n); }
inline std::string ReadShownScene() { return ReadName(ShownPath()); }
inline bool WriteShownScene(const std::string &n) { return WriteName(ShownPath(), n); }

inline int MinuteNow() {
    NSDateComponents *c = [NSCalendar.currentCalendar components:NSCalendarUnitHour | NSCalendarUnitMinute fromDate:NSDate.date];
    return (int)(c.hour * 60 + c.minute);
}

// sceneconfig::ChooseScene: `avoid` is skipped unless it is the only thing left.
inline const scenes::Resolved &ChooseScene(const std::vector<scenes::Resolved> &active,
                                           const std::string &avoid) {
    std::vector<size_t> pool;
    for (size_t i = 0; i < active.size(); i++)
        if (active[i].name != avoid) pool.push_back(i);
    if (pool.empty()) return active[0];
    return active[pool[arc4random_uniform((uint32_t)pool.size())]];
}

inline std::vector<scenes::Resolved> ResolveAppearanceSlot(const AppearanceSlot &slot,
                                                         std::vector<std::string> *rejected) {
    std::vector<scenes::Resolved> out;
    for (const std::string &name : slot.scenes) {
        const scenes::Resolved r = scenes::Resolve(name);
        if (r.ok) {
            bool seen = false;
            for (const scenes::Resolved &x : out) seen = seen || x.name == r.name;
            if (!seen) out.push_back(r);
        } else if (rejected && std::find(rejected->begin(), rejected->end(), name) == rejected->end()) {
            rejected->push_back(name);
        }
    }
    return out;
}

// sceneconfig::ActiveInPeriodsNow, extended with `scene_schedule=appearance` (follow macOS
// Light/Dark appearance; when Light/Dark has no valid scenes, falls back to the other).
inline std::vector<scenes::Resolved> ActiveNow(const Settings &s, std::vector<std::string> *rejected,
                                               void (*log)(const wchar_t *, ...)) {
    if (s.sceneSchedule == SceneSchedule::Appearance) {
        const bool dark = SystemIsDark();
        const AppearanceSlot &primary = dark ? s.darkAppearance : s.lightAppearance;
        const AppearanceSlot &other = dark ? s.lightAppearance : s.darkAppearance;
        std::vector<scenes::Resolved> mine = ResolveAppearanceSlot(primary, rejected);
        if (!mine.empty()) return mine;
        if (log && !primary.scenes.empty())
            log(L"scenes: every scene switched on for %hs appearance is one this build does not have -- "
                L"choosing from the other appearance's instead", dark ? "dark" : "light");
        return ResolveAppearanceSlot(other, rejected);
    }
    {
        size_t a = 0, b = 0;
        if (log && scenes::PeriodsCollide(s.periods, &a, &b))
            log(L"scenes: two periods both start at %hs -- the later one in the file can "
                L"never run", scenes::ClockTimeText(s.periods[a].start).c_str());
    }
    scenes::PeriodPick how = scenes::PeriodPick::Period;
    int chosen = -1;
    std::vector<scenes::Resolved> out =
        scenes::ActiveInPeriods(s.periods, MinuteNow(), false, rejected, &how, &chosen);
    if (log && how == scenes::PeriodPick::UnknownOnly && chosen >= 0)
        log(L"scenes: every scene switched on in the period starting at %hs is one this "
            L"build does not have -- choosing from every period's instead",
            scenes::ClockTimeText(s.periods[(size_t)chosen].start).c_str());
    return out;
}

// sceneconfig::MusicFor / MusicNow: the active slot's own track, or the file's `bgm_track`.
inline std::string MusicNow(const Settings &s) {
    if (s.sceneSchedule == SceneSchedule::Appearance) {
        const AppearanceSlot &slot = SystemIsDark() ? s.darkAppearance : s.lightAppearance;
        return slot.music.empty() ? s.set.bgmTrack : slot.music;
    }
    const int at = s.periods.empty() ? -1 : scenes::PeriodAt(s.periods, MinuteNow());
    if (at < 0 || (size_t)at >= s.periods.size() || s.periods[(size_t)at].music.empty())
        return s.set.bgmTrack;
    return s.periods[(size_t)at].music;
}

// sceneconfig::Pick: the scene to show now. **Not a draw** -- the draw happened between
// screens, in Requeue, and this reads its answer out of the queue. `keepIfStillValid`
// is the scene already chosen (the gate's narrow question); empty at startup.
inline scenes::Resolved Pick(const Settings &s, void (*log)(const wchar_t *, ...),
                             const std::string &keepIfStillValid = std::string()) {
    std::vector<std::string> rejected;
    std::vector<scenes::Resolved> active = ActiveNow(s, &rejected, log);
    for (const std::string &r : rejected)
        if (log) log(L"scenes: '%hs' is not a scene this build has -- ignored", r.c_str());
    if (active.empty()) {
        if (log) log(L"scenes: nothing active -- falling back to night_1");
        active.push_back(scenes::Resolve("night_1"));
    }
    if (!keepIfStillValid.empty()) {
        for (const scenes::Resolved &a : active) {
            if (a.name != keepIfStillValid) continue;
            if (log) {
                log(L"scenes: re-read the config -- '%hs' is still active, keeping it",
                    keepIfStillValid.c_str());
                log(L"scenes: showing %hs of %d active -- room %hs, Idle_%02d, character %hs",
                    a.name.c_str(), (int)active.size(), a.room.c_str(), a.idle, a.character.c_str());
            }
            return a;
        }
        if (log) log(L"scenes: re-read the config -- '%hs' is no longer among the %d "
                     L"active, choosing again", keepIfStillValid.c_str(), (int)active.size());
    }
    const std::string queued = ReadNextScene();
    scenes::Resolved now = ChooseScene(active, std::string());
    bool fromQueue = false;
    if (!queued.empty()) {
        for (const scenes::Resolved &a : active)
            if (a.name == queued) { now = a; fromQueue = true; break; }
        if (!fromQueue && log)
            log(L"scenes: '%hs' was queued but is no longer active -- drew %hs instead",
                queued.c_str(), now.name.c_str());
    }
    if (log) log(L"scenes: showing %hs of %d active -- room %hs, Idle_%02d, character %hs",
                 now.name.c_str(), (int)active.size(), now.room.c_str(), now.idle,
                 now.character.c_str());
    if (!fromQueue) WriteNextScene(now.name);
    return now;
}

// sceneconfig::Requeue, between screens. `rotate` is true from exactly one caller: the
// session has been unlocked for fifteen seconds (R57), once per gap between screens;
// false from the minute tick, which only keeps the queue in season. `drawing` is kept
// in step with the queue. Returns whether the queue moved.
inline bool Requeue(const Settings &s, bool rotate, std::string *drawing,
                    void (*log)(const wchar_t *, ...)) {
    std::vector<scenes::Resolved> active = ActiveNow(s, nullptr, nullptr);
    if (active.empty()) return false;

    const std::string queued = ReadNextScene();
    bool eligible = false;
    for (const scenes::Resolved &a : active)
        if (a.name == queued) { eligible = true; break; }

    // One rotation per screen, not one per park (R91).
    const std::string shown = ReadShownScene();
    const bool rotatedSinceShown = !shown.empty() && eligible && queued != shown;
    if (rotate && rotatedSinceShown && log)
        log(L"scenes: the queue already names '%hs', which no screen has drawn since '%hs' -- "
            L"this rotation is declined, one room per screen (R91)", queued.c_str(), shown.c_str());

    std::string want = queued;
    const std::string &avoid = shown.empty() ? queued : shown;
    if (!eligible || (rotate && !rotatedSinceShown))
        want = ChooseScene(active, avoid).name;
    if (want != queued) {
        WriteNextScene(want);
        if (log) log(L"scenes: next screen is '%hs' rather than '%hs' (%hs)",
                     want.c_str(), queued.empty() ? "(nothing)" : queued.c_str(),
                     eligible ? "rotated" : "no longer eligible");
    }
    if (drawing) *drawing = want;
    return want != queued;
}

} // namespace macconfig
