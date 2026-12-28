// The two languages: the program's (the window's panel, notices and title, the comments it writes into
// game_settings.txt, the messages of the game program), English by default or German; and the game's
// own, which the firmware's user settings tell it (rom.hpp, FirmwareSettings::language): the EU version
// has English, French, German, Italian and Spanish. The game reads it once as it boots (its message bank,
// Message::LoadText), so a change starts the game again (frontend.hpp, frontend_restart_requested).
#pragma once

#include <cstdint>
#include <string>

namespace ds {

enum class UiLang : uint8_t { En, De };

// The program's language now; set by the settings and the panel (F10).
UiLang ui_lang();
void set_ui_lang(UiLang lang);

// The text in the program's language.
inline const char* tr(const char* en, const char* de) { return ui_lang() == UiLang::De ? de : en; }

// "en" (also "english", "englisch") / "de" ("deutsch", "german"); false if neither.
bool parse_ui_lang(const std::string& text, UiLang& lang);
const char* ui_lang_key(UiLang lang);  // "en" / "de"

// The game's languages, numbered as the firmware does: English 1, French 2, German 3, Italian 4, Spanish 5.
constexpr int kGameLanguages[] = {1, 2, 3, 4, 5};
constexpr int kGameLanguageCount = 5;
// "en", "fr", "de", "it", "es" (also the language's name in English, in German and in itself, or the
// firmware's number) -> the firmware's number; -1 if none.
int parse_game_language(const std::string& text);
const char* game_language_key(int language);   // 1 -> "en", 2 -> "fr", ...; anything else "en"
const char* game_language_name(int language);  // "English", "Francais", "Deutsch", "Italiano", "Espanol"
int game_language_index(int language);         // 1 -> 0, ... 5 -> 4; anything else 0

}  // namespace ds
