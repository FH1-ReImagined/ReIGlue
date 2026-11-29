/**
 * @file        platform/dynlib_error.h
 * @brief       Why a library did not load, in words a player can act on (FH1 #980)
 *
 * Header only and free of the SDK's dependencies, so tests (and the standalone loader test)
 * build it without the runtime.
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace rex::platform {

// One or two plain sentences of what a player can do about a Windows error from LoadLibrary,
// for the common codes; empty for the others.
inline std::string_view WindowsLoadErrorAdvice(uint32_t code) {
  switch (code) {
    case 5:  // ERROR_ACCESS_DENIED
      return "Security software may be blocking the file, or the file's or folder's permissions do "
             "not allow reading or running it. Look in the security software's quarantine or "
             "protection history and allow the file, check the permissions, then rebuild the "
             "game.";
    case 225:  // ERROR_VIRUS_INFECTED
    case 226:  // ERROR_VIRUS_DELETED
      return "Security software may be blocking the file: look in its quarantine or protection "
             "history, allow the file, then rebuild the game.";
    case 126:  // ERROR_MOD_NOT_FOUND
      return "Windows does not say which file is missing: if the file named here exists, a file it "
             "needs is missing, not that one (security software may have removed it). Rebuild the "
             "game, and install the current Microsoft Visual C++ Redistributable (x64).";
    case 127:  // ERROR_PROC_NOT_FOUND
      return "A file it needs is out of date: rebuild the game, and install the latest Microsoft "
             "Visual C++ Redistributable (x64).";
    case 193:  // ERROR_BAD_EXE_FORMAT
    case 216:  // ERROR_EXE_MACHINE_TYPE_MISMATCH
      return "The file is damaged or not a 64-bit Windows library: rebuild the game.";
    case 577:  // ERROR_INVALID_IMAGE_HASH
      return "Windows refused the file's signature (often security software or a damaged file): "
             "allow the file in your security software, then rebuild the game.";
    case 1114:  // ERROR_DLL_INIT_FAILED
      return "The library failed while starting: rebuild the game; security software that hooks "
             "into programs can also cause this.";
    case 1260:  // ERROR_ACCESS_DISABLED_BY_POLICY
      return "A policy set on this PC blocks the file: allow the game's folder in that policy.";
    case 8:     // ERROR_NOT_ENOUGH_MEMORY
    case 14:    // ERROR_OUTOFMEMORY
    case 1455:  // ERROR_COMMITMENT_LIMIT
      return "Windows ran out of memory: close other programs (or enlarge the page file) and try "
             "again.";
    default:
      break;
  }
  // ERROR_SYSTEM_INTEGRITY_*, "An Application Control policy has blocked this file": Smart
  // App Control's reputation verdicts (4556-4558, 4580, 4582), its reputation service out of
  // reach (4559, 4581), and a policy of the PC's own (4550-4555).
  if ((code >= 4556 && code <= 4558) || code == 4580 || code == 4582) {
    return "Smart App Control blocked the file: it cannot be told to allow one file, only turned "
           "off (Windows Security > App & browser control).";
  }
  if (code == 4559 || code == 4581) {
    return "Windows could not check the file's reputation: connect to the internet and try "
           "again.";
  }
  if (code >= 4550 && code <= 4555) {
    return "An application control policy on this PC blocks the file: the PC's administrator has "
           "to allow it.";
  }
  return {};
}

// The system's text for an error made one line: line breaks as spaces, no space at either end.
inline std::string OneLine(std::string_view text) {
  std::string line;
  line.reserve(text.size());
  for (char c : text) {
    const bool space = c == '\r' || c == '\n' || c == '\t' || c == ' ';
    if (space) {
      if (!line.empty() && line.back() != ' ')
        line += ' ';
    } else {
      line += c;
    }
  }
  while (!line.empty() && line.back() == ' ')
    line.pop_back();
  return line;
}

// "Windows error 5: Access is denied. Security software may be blocking the file: ...": the
// code, the system's text for it (FormatMessage's, may be empty) and the advice, if any.
// FORMAT_MESSAGE_IGNORE_INSERTS leaves "%1" where the file's name goes (193: "%1 is not a valid
// Win32 application."): `file` takes its place, in whatever language the text is.
inline std::string DescribeWindowsLoadError(uint32_t code, std::string_view system_text,
                                            std::string_view file = "the file") {
  std::string text = "Windows error " + std::to_string(code);
  std::string message = OneLine(system_text);
  for (size_t at = message.find("%1"); at != std::string::npos;
       at = message.find("%1", at + file.size())) {
    message.replace(at, 2, file);
  }
  if (message.empty()) {
    text += '.';
  } else {
    text += ": ";
    text += message;
    if (text.back() != '.')
      text += '.';
  }
  const std::string_view advice = WindowsLoadErrorAdvice(code);
  if (!advice.empty()) {
    text += ' ';
    text += advice;
  }
  return text;
}

// dlerror()'s text (it names the file and the reason), or a stand-in when there is none.
inline std::string DescribeDlopenError(const char* dlerror_text) {
  std::string text = dlerror_text ? OneLine(dlerror_text) : std::string();
  if (text.empty())
    return "dlopen failed without a reason.";
  if (text.back() != '.')
    text += '.';
  return text;
}

}  // namespace rex::platform
