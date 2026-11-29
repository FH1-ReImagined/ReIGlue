// FH1 (#980): the reason a library did not load, from a Windows error code or dlerror()'s text.
#include <rex/platform/dynlib_error.h>

#include <cstdio>
#include <string>
#include <string_view>

int main() {
  using namespace rex::platform;
  unsigned failures = 0;
  auto check = [&](bool result, const char* what) {
    if (!result) {
      std::printf("FAIL: %s\n", what);
      ++failures;
    }
  };
  auto contains = [](const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
  };

  // FormatMessage's text ends in a period and CRLF: one line, the code first, then the advice.
  const std::string denied = DescribeWindowsLoadError(5, "Access is denied.\r\n");
  check(denied ==
            "Windows error 5: Access is denied. Security software may be blocking the file, or the "
            "file's or folder's permissions do not allow reading or running it. Look in the "
            "security software's quarantine or protection history and allow the file, check the "
            "permissions, then rebuild the game.",
        "5: code, text, advice (security software and permissions)");
  check(!contains(denied, "\r") && !contains(denied, "\n"), "5: one line");
  check(denied.back() == '.', "5: ends a sentence");

  // 126: Windows does not say which file is missing, and the file named is the library itself.
  check(DescribeWindowsLoadError(126, "The specified module could not be found.\r\n") ==
            "Windows error 126: The specified module could not be found. Windows does not say "
            "which file is missing: if the file named here exists, a file it needs is missing, "
            "not that one (security software may have removed it). Rebuild the game, and install "
            "the current Microsoft Visual C++ Redistributable (x64).",
        "126");
  check(contains(DescribeWindowsLoadError(193, "%1 is not a valid Win32 application.\r\n",
                                          "rexgpu-xenos.dll"),
                 "Windows error 193: rexgpu-xenos.dll is not a valid Win32 application. The file "
                 "is damaged"),
        "193: the file's name for the insert");
  check(DescribeWindowsLoadError(87, "%1 ist keine zulässige Win32-Anwendung.", "x.dll") ==
            "Windows error 87: x.dll ist keine zulässige Win32-Anwendung.",
        "the insert in another language");
  check(DescribeWindowsLoadError(87, "Cannot open %1, %1 is busy.") ==
            "Windows error 87: Cannot open the file, the file is busy.",
        "inserts without a name");
  check(DescribeWindowsLoadError(87, "a %1 b", "%1") == "Windows error 87: a %1 b.",
        "a name that holds an insert");
  check(contains(DescribeWindowsLoadError(1114,
                                          "A dynamic link library (DLL) initialization "
                                          "routine failed.\r\n"),
                 "The library failed while starting"),
        "1114");
  for (uint32_t code : {4556u, 4557u, 4558u, 4580u, 4582u}) {
    check(contains(DescribeWindowsLoadError(code,
                                            "An Application Control policy has blocked "
                                            "this file.\r\n"),
                   "Smart App Control blocked the file"),
          "Smart App Control's verdicts");
  }
  for (uint32_t code : {4559u, 4581u}) {
    check(contains(DescribeWindowsLoadError(code, ""), "connect to the internet"),
          "reputation service out of reach");
  }
  for (uint32_t code : {4550u, 4551u, 4555u}) {
    check(contains(DescribeWindowsLoadError(code, ""), "administrator"), "a policy of the PC's");
  }
  check(WindowsLoadErrorAdvice(4560).empty() && WindowsLoadErrorAdvice(4579).empty() &&
            WindowsLoadErrorAdvice(4583).empty(),
        "other codes near them have no advice");
  for (uint32_t code : {8u, 14u, 1455u}) {
    check(contains(DescribeWindowsLoadError(code, ""), "ran out of memory"), "memory codes");
  }
  check(DescribeWindowsLoadError(225, "x") ==
                "Windows error 225: x. Security software may be blocking the file: look in its "
                "quarantine or protection history, allow the file, then rebuild the game." &&
            contains(DescribeWindowsLoadError(226, "x"), "Security software may be blocking"),
        "virus codes");

  // A code without advice: the code and the text alone; no text at all: the code alone.
  check(DescribeWindowsLoadError(87, "The parameter is incorrect.\r\n") ==
            "Windows error 87: The parameter is incorrect.",
        "no advice");
  check(DescribeWindowsLoadError(87, "") == "Windows error 87.", "no text");
  check(DescribeWindowsLoadError(87, " \r\n") == "Windows error 87.", "blank text");
  check(DescribeWindowsLoadError(87, "No period") == "Windows error 87: No period.",
        "a period is added");
  // A message of several lines becomes one.
  check(DescribeWindowsLoadError(87, "First line.\r\nSecond  line.\r\n") ==
            "Windows error 87: First line. Second line.",
        "several lines");

  // dlerror(): its text as it is, one line; nothing: a stand-in.
  check(DescribeDlopenError("/x/librexgpu-xenos.so: cannot open shared object file: No such file "
                            "or directory") ==
            "/x/librexgpu-xenos.so: cannot open shared object file: No such file or directory.",
        "dlerror text");
  check(DescribeDlopenError(nullptr) == "dlopen failed without a reason.", "dlerror null");
  check(DescribeDlopenError("") == "dlopen failed without a reason.", "dlerror empty");

  if (failures) {
    std::printf("%u dynlib error checks failed\n", failures);
    return 1;
  }
  std::printf("Library load errors: codes, system text, advice and dlerror pass\n");
  return 0;
}
