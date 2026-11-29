// Copyright (c) 2026 Sean O'Connor. BSD 3-Clause; see LICENSE.
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>

#include <rex/platform/dynlib.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

using rex::platform::DynamicLibrary;

int main(int argc, char** argv) {
#if defined(_WIN32)
  // A file that is not a library must fail with its error, never with a dialog box.
  SetErrorMode(SEM_FAILCRITICALERRORS);
#endif
  assert(argc == 2);
  const std::filesystem::path fixture = argv[1];
  const auto missing = fixture.parent_path() / "missing-dynlib-fixture";
  assert(std::filesystem::is_regular_file(fixture));
  assert(!std::filesystem::exists(missing));

  // Installed on disk, but not injected: probing must not load it.
  DynamicLibrary probe;
  assert(!probe.LoadIfLoaded(fixture));
  assert(!probe);
  assert(probe.GetRawSymbol("DynlibFixtureValue") == nullptr);
  assert(!probe.LoadIfLoaded(missing));

  DynamicLibrary injector;
  assert(injector.Load(fixture));
  assert(probe.LoadIfLoaded(fixture));
  auto value = probe.GetSymbol<int (*)()>("DynlibFixtureValue");
  assert(value && value() == 511);
  assert(probe.GetRawSymbol("MissingSymbol") == nullptr);

  // The probe owns a reference, so releasing the original loader is safe.
  injector.Close();
  assert(value() == 511);
  {
    DynamicLibrary moved(std::move(probe));
    assert(!probe);
    assert(moved.GetSymbol<int (*)()>("DynlibFixtureValue")() == 511);
    DynamicLibrary assigned;
    assigned = std::move(moved);
    assert(!moved);
    assert(assigned.GetSymbol<int (*)()>("DynlibFixtureValue")() == 511);
  }
  // No leaked or pinned reference after the last owner dies.
  assert(!probe.LoadIfLoaded(fixture));

  assert(injector.Load(fixture));
  assert(probe.LoadIfLoaded(fixture));
  // A failed replacement clears the previous reference, as Load does.
  assert(!probe.LoadIfLoaded(missing));
  assert(!probe);
  injector.Close();
  assert(!probe.LoadIfLoaded(fixture));
  probe.Close();
  probe.Close();

  // FH1 (#980): a failed Load says why, from the operating system's own error.
  {
    const auto not_library = fixture.parent_path() / "not-a-dynlib-fixture.dll";
    {
      std::ofstream file(not_library, std::ios::binary);
      file << "This is a text file, not a library.\n";
    }
    DynamicLibrary library;
    std::string error;
    assert(!library.Load(not_library, rex::platform::SymbolResolution::kImmediate, &error));
    assert(!library);
    std::cout << "Not a library: " << error << "\n";
#if defined(_WIN32)
    // ERROR_BAD_EXE_FORMAT, its system text with the file's name, and the advice for it.
    assert(error.rfind("Windows error 193: ", 0) == 0);
    assert(error.find("not-a-dynlib-fixture.dll") != std::string::npos);
    assert(error.find("%1") == std::string::npos);
    assert(error.find("rebuild the game") != std::string::npos);
#else
    assert(error.find("not-a-dynlib-fixture") != std::string::npos);
#endif
    std::filesystem::remove(not_library);

    error.clear();
    assert(!library.Load(missing, rex::platform::SymbolResolution::kLazy, &error));
    std::cout << "Missing: " << error << "\n";
#if defined(_WIN32)
    assert(error.rfind("Windows error 126: ", 0) == 0);
#else
    assert(error.find("missing-dynlib-fixture") != std::string::npos);
#endif
    // The error is only written on failure, and the two-argument Load is unchanged.
    error = "unchanged";
    assert(library.Load(fixture, rex::platform::SymbolResolution::kLazy, &error));
    assert(error == "unchanged");
    library.Close();
    assert(!library.Load(missing));
  }
  std::cout << "Loaded-only library probe: absent, installed, loaded, ownership and unload pass\n";
}
