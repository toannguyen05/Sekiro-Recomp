// Sekiro: Shadows Die Twice settings for the game-agnostic runtime (see framework/runtime/game.h).
#include "game.h"

const RtGame rt_game = {
    .name = "Sekiro",
    .exe = "sekiro.exe",
    .win_dir = "C:\\Sekiro",
    .data_name = "sekiro-recomp",
    .log_name = "Sekiro-recomp",
    .env_prefix = "SEKIRO",
    .steam_folder = "Sekiro",
    .steam_app_id = 814380,
    .relaunch_prefix = "sekiro",
    .computer_name = "SEKIRO-IOS",
    .pick_folder_msg = "Choose your Sekiro folder: the one that contains sekiro.exe.",
    // The Steam build's sekiro.exe is encrypted by SteamStub; the translation is made from the unpacked copy
    // (Steamless), which is bundled in the app under this name and loaded instead of <game folder>/sekiro.exe.
    .image = "sekiro.unpacked.exe",
};
