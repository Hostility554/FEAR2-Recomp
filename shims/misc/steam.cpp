// steam_api.dll: FEAR2.exe only touches four exports from it. There is no
// real Steam client here, so SteamAPI_Init() reports success (Valve's own
// SDK docs say games must handle Steam being unavailable gracefully, and
// FEAR2's saves already go through our own vfs cloud-saves path, not
// Steam's), and SteamApps() returns NULL rather than a fabricated interface
// pointer -- every real Steamworks interface is a COM-style vtable we would
// otherwise have to invent blind, with no way to know which of its many
// methods the game actually calls until one faults. NULL is the documented,
// expected "Steam not available" case every Steamworks-integrated game is
// required to handle.
#include "../shim.h"

CDECL(steam_api, SteamAPI_Init) { return 1; }
CDECL(steam_api, SteamAPI_Shutdown) { return 0; }
CDECL(steam_api, SteamAPI_RunCallbacks) { return 0; }
CDECL(steam_api, SteamApps) { return 0; }
