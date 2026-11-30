<p align="center">
  <img src="docs/images/logo.svg" alt="ScrapC" width="520">
</p>

<h1 align="center">ScrapC</h1>

<p align="center">A recreation of Scrapland Remastered in C that runs natively on Linux and Windows.</p>

## What is this?

ScrapC is a fan project that rebuilds Scrapland Remastered 1.6.1 (the GOG build) in C. It was made by studying how the original game works, function by function, and writing new code that does the same. It contains none of the original code, and it behaves like the original game.

It is not affiliated with MercurySteam or the publishers.

## What you need

ScrapC does not include any game files. You need the game files of a legally owned Scrapland Remastered, the `.packed` files of the GOG release. Install the game as usual and ScrapC will use its data.

## What it gives you today

- Runs natively on Linux and on Windows, 64 bit.
- A Vulkan renderer. Direct3D 8 is gone.
- Videos play through FFmpeg.
- Its own sound mixer replaces the old FMOD.
- No GOG or Steam account features. The store code was removed.
- A Display option in the video settings: Windowed, Borderless or Fullscreen.
- The window can be resized, and the game renders at the real window size.

## Progress

<p align="center"><img src="docs/images/progress.svg" alt="ScrapC progress" width="840"></p>

Almost all of the project is done (the graphic shows 96%). The recreation in C and the Linux and 64 bit builds are at 100%, the clean code at 90% (open: Ghidra symbols) and the renderer and media at 93% (open: some checks on the PC: gamepad, mouse, Alt-Tab). The port of the Python scripts to C (issue #2) is at 99% and Python 1.5.2 is gone from the game, the build and the repo (the tag interp-final keeps the last state with it). Mods can change data but cannot ship Python scripts. Only tools/ghidra/python152 keeps the 1.5.2 headers for the Ghidra import. A deterministic test mode makes every test run repeat byte for byte. The multiplayer (issue #1) is at 86%. It was rebuilt on a second design, merged into main in November 2026. Single player and multiplayer run one simulation and players are part of it (a player list of one is single player). The server replicates every entity class and its state by declared tables, so a joined player sees and hears the city like single player, and the own character is predicted on the client with rollback. Modes are Coop story for up to 8 players (every chapter from first mission to the credits passes automatic runs with 2 and with 8 players), Free roam and Sandbox with the whole city and its free activities, six factions, and the original's seven PvP modes. 64 players in one level fit the server's tick budget. It keeps the encrypted UDP protocol, the headless level instances, the coordinator with travel between levels and saved players, hosting from the menus or on a dedicated server, the list server and the LAN search. It was only tested on one machine with simulated delay, jitter and loss. A test between two real machines is still open. Single player is proven unchanged by the regression tests. See [docs/multiplayer.md](docs/multiplayer.md) for details. The overall number once went down from 77% because the planned work grew (removing the object library was added), not because something was undone. The percentages are estimates, and each step is weighted by its share of the work (recreation in C 30, clean C code 10, renderer and media 10, Linux and 64 bit 10, Python scripts 25, multiplayer 15).

For developers: the graphic is drawn by `tools/progress/progress.py` from `tools/progress/progress.json`. Change the JSON when a milestone moves and run the script.

## Getting it

There are no ready-made downloads yet. For now you build it yourself. The steps are in [docs/building.md](docs/building.md).

## How to play

Once built, put ScrapC (Linux) or ScrapC.exe (Windows) together with its libraries into the Bin folder of your installed game. Start it from there, the same way you would start the original Scrap.exe.

The key next to 1 (backquote, `^` on a German keyboard) opens a console for commands and engine variables. The commands are described in [docs/console.md](docs/console.md).

On Linux, settings and saves go to your user data folder (`XDG_DATA_HOME`, normally `~/.local/share/MercurySteam/Scrapland`).

For multiplayer open Multiplayer in the main menu and press Free roam to join or host a world. See [docs/multiplayer.md](docs/multiplayer.md).

## Plans

- Porting the game's Python script system to C, step by step (issue #2).

## Prior work and thanks

This project builds on the work of the ReScrap community:

- ReScrap ScrapHacks: https://gitdab.com/ReScrap/ScrapHacks (`.packed` format, Kaitai specs, notes for the 2004 exe)
- ReScrap ScrapModLoader: https://gitdab.com/ReScrap/ScrapModLoader
- ReScrap ScrapMods: https://gitdab.com/ReScrap/ScrapMods

## Where the code lives

The code is hosted on Gitea at git.lixsl.net and mirrored to GitHub at https://github.com/Blackwolf1337/scrapland.

## For developers

- [Building and running](docs/building.md)
- [Testing](docs/testing.md)
- [Multiplayer](docs/multiplayer.md)
- [Development notes](docs/development.md)
- [All documentation](docs/README.md)
