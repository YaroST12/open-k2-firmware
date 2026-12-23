// The page names on the telemetry rail: at most 8 characters, one table. A page reads the same slot in every rotation,
// so its name never stretches or squeezes the rail. The consteval constructor rejects a longer literal at compile time.
#pragma once

#include <array>
#include <cstddef>
#include <string_view>

namespace k2::rail {

inline constexpr size_t kTitleMax = 8;

struct Title {
    char s[kTitleMax + 1]{};
    constexpr Title() = default;
    template <size_t N>
        requires(N <= kTitleMax + 1)
    consteval Title(const char (&a)[N]) {
        for (size_t i = 0; i < N; i++) s[i] = a[i];
    }
    constexpr operator std::string_view() const { return s; }
    constexpr bool operator==(const Title &o) const { return std::string_view(s) == std::string_view(o.s); }
};

// k2-plain-begin: consteval Title copies the literal into its own array (a 3-8 character name is not worth a string-table slot)
inline constexpr Title kNone{""};   // Home and a page that has no rail text
// A masthead is the page's own name, the row or page you came from, in upper case; shortened only when it does not fit (8 characters).
// Rotation pages.
inline constexpr Title kHome{"HOME"}, kNum{"NUMBERS"}, kTest{"SCAN"}, kLine{"LINES"}, kK2{"K2"}, kGraph{"TRENDS"}, kRipple{"RIPPLE"};
// Scan protocols (the charger test: masthead SCAN, its settings SETUP, user 2026-12-19) stages.
inline constexpr Title kWait{"WAITING"}, kResult{"RESULTS"}, kSteps{"STEPS"}, kDetail{"DETAIL"};
// Bench places (the Who's attached tabs name themselves with these).
inline constexpr Title kMeter{"METER"}, kCharger{"CHARGER"}, kCable{"CABLE"}, kSink{"SINK"}, kBattery{"BATTERY"}, kLog{"LOG"}, kLink{"LINK"};
// Menus and tool pages. The cards are the Charger library; the cable read is the Cable place.
inline constexpr Title kSys{"SYSTEM"}, kDiagnosis{"PD DIAG"}, kFcTrig{"TRIGGER"}, kPdTrig{"PD TRIG"},
    kSpoof{"SPOOF"}, kUsb{"USB LINK"}, kRotate{"AUTOROT"}, kShare{"SHARE"}, kTwin{"TWIN"}, kTwins{"SINK LIB"}, kProbe{"PROBE"}, kStress{"STRESS"},
    kSpec{"PD SPEC"}, kMemory{"MEMORY"}, kDisplay{"DISPLAY"}, kHomeBoxes{"HOME BOX"}, kDim{"DIM"}, kOff{"OFF"}, kTools{"TOOLS"}, kLimit{"LIMIT"},
    kQr{"QR"}, kLibrary{"LIBRARY"}, kCompat{"COMPAT"}, kChgLib{"CHG LIB"}, kCtSetup{"SETUP"},
    kSupply{"SUPPLY"}, kFuse{"FUSE"}, kChgLimit{"CHG LIM"};
inline constexpr Title kCards = kChgLib, kEmarker{"CBL LIB"};   // CHG LIB beside SINK LIB (coordinator 2026-12-05)
// k2-plain-end

// The Bench places in Place order (ui_tools.hpp; src/ui/ui_tools.cpp pins the count).
inline constexpr size_t kPlaceCount = 7;
inline constexpr const Title *kPlace[kPlaceCount] = {&kMeter, &kCharger, &kCable, &kSink, &kBattery, &kLog, &kK2};
constexpr const Title &place(unsigned i) { return *kPlace[i < kPlaceCount ? i : 0]; }

inline constexpr std::array kAll = {kHome, kNum, kTest, kLine, kK2, kGraph, kRipple, kWait, kResult, kSteps, kDetail, kMeter, kCharger, kCable,
                                    kSink, kBattery, kLog, kLink, kSys, kDiagnosis, kFcTrig, kPdTrig, kSpoof, kUsb,
                                    kRotate, kShare, kTwin, kTwins, kProbe, kStress, kSpec, kMemory, kDisplay, kHomeBoxes, kDim, kOff, kTools, kLimit,
                                    kQr, kLibrary, kCompat, kChgLib, kCtSetup, kSupply, kFuse, kChgLimit};

// Every name is present and unique: two pages never share a name.
constexpr bool all_distinct() {
    for (size_t i = 0; i < kAll.size(); i++) {
        if (std::string_view(kAll[i]).empty()) return false;
        for (size_t j = i + 1; j < kAll.size(); j++)
            if (kAll[i] == kAll[j]) return false;
    }
    return true;
}
static_assert(all_distinct(), "rail names: non-empty and unique");
// The Tools row is "Sink library": its masthead is the closest that fits the cell (Title itself refuses a longer literal).
static_assert(std::string_view(kTwins) == "SINK LIB" && std::string_view(kTwins).size() <= kTitleMax, "Sink library masthead fits");

}  // namespace k2::rail
