// The tools' language: the launcher's console, report and questions, the asset export's messages and
// overview. English by default, or German: as chosen in the game's window (language= in
// game_settings.txt, which the launcher reads) or with the launcher's --language.
#pragma once

namespace toollang {

enum class Lang { En, De };

inline Lang current = Lang::En;

// The text in the tools' language.
inline const char* tr(const char* en, const char* de) { return current == Lang::De ? de : en; }

}  // namespace toollang
