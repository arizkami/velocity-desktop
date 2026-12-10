#pragma once
// SphereOS's user-interface languages: English (the source text) and Thai.
//
//   label(tr("Move to Trash"), ...)                 -> "ย้ายไปที่ถังขยะ" when Thai is on
//   trc("menu", "View")                             -> the same English text in a context of its own
//   trf("Copying %1 of %2", done, total)            -> translated, then %1 %2 ... filled in
//   trn("%1 item", "%1 items", n)                   -> English's singular / plural, Thai's one form
//   i18n::strftime(tr("%b %-d, %Y at %H:%M"), tm)   -> month / day names and the year (B.E. in Thai)
//
// The catalogues are po/<lang>/*.po (gettext's PO format), built into the program, so no locale needs
// to be generated on the machine. The language: $SPHERE_LANG, else `language = en | th` in
// ~/.config/sphereos/settings.conf (System Settings > General > Language & Region), else the
// locale ($LANGUAGE, $LC_ALL, $LC_MESSAGES, $LANG). Apps re-read it with the "settings" message
// and draw again: tr() is looked up every time, so strings change language at once.
//
// Text kept in tables (menus, columns) stays English there, marked with N_() for the extractor
// (tools/i18n/extract.py), and goes through tr() where it is shown. Self-contained: the
// compositor builds this file too, without the rest of libsphere.
#include <ctime>
#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>

#define N_(s) s   // marks text for the catalogue without translating it here

namespace i18n {

enum class Lang { En, Th };

Lang lang();
const char* code();            // "en" / "th"
bool thai();                   // lang() == Lang::Th
void setLang(Lang l);          // for this process (tests, tools)
// Reads the setting again (after the "settings" message); true when the language changed.
bool reload();
// the setting's value: "" (follow the system), "en" or "th"
std::string setting();

// the translation of `en` (in `context`), or `en` itself; the reference stays valid. Text without a
// translation is kept for the life of the process, so pass only the program's own text, never
// changing data (file names, network names, progress lines)
const std::string& tr(std::string_view en);
const std::string& trc(std::string_view context, std::string_view en);

// %1 ... %9 in `pattern` replaced by args (%% is a %)
std::string format(std::string_view pattern, std::initializer_list<std::string_view> args);

namespace detail {
inline std::string str(std::string_view s) { return std::string(s); }
inline std::string str(const std::string& s) { return s; }
inline std::string str(const char* s) { return s ? s : ""; }
inline std::string str(char c) { return std::string(1, c); }
template <class T, std::enable_if_t<std::is_integral_v<T>, int> = 0>
std::string str(T v) { return std::to_string(v); }
std::string str(double v);
inline std::string str(float v) { return str((double)v); }
}

std::string formatv(std::string_view pattern, const std::string* args, size_t n);

template <class... A>
std::string trf(std::string_view en, const A&... a) {
    const std::string s[] = {detail::str(a)..., std::string()};
    return formatv(tr(en), s, sizeof...(A));
}
template <class... A>
std::string trcf(std::string_view context, std::string_view en, const A&... a) {
    const std::string s[] = {detail::str(a)..., std::string()};
    return formatv(trc(context, en), s, sizeof...(A));
}
// singular for n == 1, else plural (Thai has one form for both); %1 is n
std::string trn(std::string_view one, std::string_view many, long long n);

// ---- dates and numbers
// strftime with the month / weekday names of the language (%a %A %b %B %h), the year in
// Thai's Buddhist era (%Y %y %C +543) and %p as ก่อนเที่ยง / หลังเที่ยง; also %-d %-m %-H %-I
// (no padding). Pass a translated pattern: tr("%b %-d, %Y at %H:%M").
std::string strftime(std::string_view pattern, const std::tm& t);
std::string monthName(int month0, bool abbreviated = false);
std::string weekdayName(int wday0, bool abbreviated = false);   // 0 = Sunday
int year(int gregorian);                                        // +543 in Thai
// the first letter of the weekday names in a calendar's header row
std::string weekdayInitial(int wday0);

} // namespace i18n

using i18n::tr;
using i18n::trc;
using i18n::trf;
using i18n::trcf;
using i18n::trn;
