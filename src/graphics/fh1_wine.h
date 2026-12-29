#pragma once
// FH1 (1560, #1131): whether the Windows build runs under Wine or Proton (a Steam Deck running
// the Windows build, for one). Wine's ntdll exports wine_get_version, Windows' does not. The
// draw limit per submission (vulkan/fh1_submission_watch.h) gives Wine the rule of the other
// platforms: the 2 s GPU timeout it is for is the Windows kernel's. Always false off Windows.

namespace rex::graphics {

bool Fh1RunningUnderWine();

}  // namespace rex::graphics
