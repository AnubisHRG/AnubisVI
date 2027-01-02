# AnubisVI: the Pharaoh edition menu

A complete in-game menu for **Miami Simulator 6** story mode on a jailbroken PS5, built on the
OpenLeonidaMenu base (v0.8.3). It loads into the running game and
draws its menu with the game's own fonts and icons.

![AnubisVI Pharaoh edition menu branding](menu/themes/Anubis/header.png)

- **Supported:** `PPSA01547` and `PPSA38500`, game versions `01.002.001` and `01.003.001`.
- **License:** MIT, see `LICENSE`. The built-in VIModLoader companion is GPL-3.0; its `LICENSE` and `THIRD-PARTY.md` are in `vimodloader/source/`.

> For your own console and game, in single player only. Back up your story save first: some options, such as cash and
> stats, change things that the game saves.

## Install

Send `build/anubisvi.elf` to the console yourself (see Build below). AnubisVI does not check
for updates and does not phone home; new versions come from Frank.

## What is in it

| Menu | What it does |
|---|---|
| Quick access | What is on now, what you used last, and the rows you added |
| Player | God mode, health, hunger and tiredness, food, movement, flying, powers, forcefield |
| Police & stealth | Set, clear or lock the wanted level, what the police do, and how well others see and hear you |
| Vehicles | Get vehicles, also with the game's ready-made looks or in place of the one you drive; customize them like in a garage, with the parts that fit, and save them; your own ones, handling, flying, protection, towing |
| Weapons | Get weapons, change their parts, aimbot, special bullets and fun guns |
| Teleport | The waypoint, many places, collectibles, hidden maps, and your own places |
| World | Weather, time, water, gravity, traffic, chaos and zombies |
| People | Bodyguards with formations and weapons, a convoy, attackers, pets, and the people near you |
| Clothes & looks | Clothes, hair, tattoos, body and face shape, saved outfits and other characters, for you and for others |
| Animations | Dances, moves, things to do, expressions of the face, and moves with somebody |
| Story & progress | Missions, cash, bank, relationship, and the profile and fitness of Jason and Lucia |
| Objects & effects | Add, move and remove objects, and play effects |
| Screen & sound | Camera, HUD, ESP, picture, screen effects, radio and [your own stations](base/docs/MUSIC.md), and **Game Mods**: the VI-Patches FPS choice (Game, 40, 60 or Unlock, held as data only) and Custom TV |
| Mods | [Mods that were made for the PC version](menu/docs/MODS.md), each with a page for its settings. Experimental, and off at first |
| Settings | Themes, [also your own](base/docs/THEMES.md), own colours and fonts, size and position of the menu, what it shows, hotkeys, the quick wheel, and the buttons that open it |

Long lists such as vehicles and weapons show a picture of what you are about to choose.

### Custom TV formats

Stand near a TV that is on and enable **Screen & sound → Game Mods Menu → TV Menu → Custom TV**.

- **Channels:** `.m3u`/`.m3u8` playlists in `/data/anubisvi/tv/`, HLS over HTTPS.
- **Movies:** `.mp4`, `.mkv`, `.mov`, `.m4v` in `/data/anubisvi/tv/movies/` — H.264
  picture; AAC, FLAC, MP3, AC-3/E-AC-3, Vorbis, Opus or PCM sound. Subtitles are
  ignored. HEVC/AV1/VP9 picture is refused (`Unsupported e=3`); convert those to H.264.
- **Sound only:** `.wav`, `.flac`, `.mp3`, `.m4a` (AAC or Apple Lossless), `.ogg`, `.opus`
  in the same movies folder, played at the TV over the still picture, with pause, seek
  and repeat. Cover art in an `.m4a` is ignored, not treated as a movie picture.
- **Album folders:** folders under `tv/movies/` (two deep at most, `Album/Disc/file`)
  show as folders in *Custom videos*; open one to play what is in it.
- **Pictures:** `.png` files in `/data/anubisvi/tv/`.

### Your music

Songs in `/data/anubisvi/music/` play on the radio: `.wav`, `.flac`, `.mp3`, `.ogg` and
`.m4a` (AAC or Apple Lossless). Each folder with songs is a station of its own; album
folders inside a station (two deep at most) show as folders under *Choose a song*.

## Controls

| Button | What it does |
|---|---|
| R3 + D-pad Right | Open or close the menu |
| R3 + D-pad Left | The quick wheel, while D-pad Left is held: point with the right stick, then let go of D-pad Left (L1 / R1: another of its five pages, Circle: use nothing) |
| D-pad Up / Down | Move |
| D-pad Left / Right | Change a value |
| Cross | Choose |
| Circle | Go back |
| Triangle | Add the row to Quick access, a hotkey, the quick wheel or the top of its page, or take it off. In a list of what you saved, it adds that one |
| L1 / R1 | The next or previous entry of the main menu, with *Settings > Layout > Menu style > Categories* |
| R3 | Search: type a word, and see the rows with it from the shown page and those below it. The make of a vehicle works too, such as `Karin` |
| L3 | In the results of a search and in Quick access: go to the place of the row in the menu |

The game keeps the sticks and all other buttons, so you can walk and drive while the menu is open.

## Make your own

See [FORKING.md](base/docs/FORKING.md) for how menus on this base are made, and look here for examples:

| Folder | What it is |
|---|---|
| `base/` | Loading, drawing, controls, the API, offsets and tests. The same as on `main`. |
| `menu/` | This menu: its pages, features, lists, images and tests |

## Build

You need `clang`, `ld.lld`, `llvm-objcopy` and `llvm-nm` (LLVM), Python 3.9 or newer, and for the
payload the PS5 payload SDK in `/opt/ps5-payload-sdk` or wherever `PS5_PAYLOAD_SDK` points.

```sh
make                              # build/anubisvi.elf, with debug information
make release                      # a build to give away, in build/release/
make deploy PS5_HOST=<address>    # build it and send it to the console, port 9021
make test                         # run the tests on your computer
make check                        # everything that must pass before a commit
make help                         # the other commands
```

[VIModLoader](vimodloader/README.md) comes as a git submodule: get it with `git submodule update --init`. It also needs LLVM 18
(`brew install llvm@18`) and, the first time, the internet. `VIMODLOADER=0` builds the menu without it.

On macOS, put Homebrew's LLVM on the path first: `export PATH="$PATH:/opt/homebrew/opt/llvm/bin"`.
`make check` also needs `clang-format`, `clang-tidy` and `ruff`.

You can send the payload before starting the game or while playing. A notification shows that it is
running. It waits for story mode, then the game shows which buttons open the menu: **R3 + D-pad Right**
unless changed in the settings. The log and settings are in `/data/anubisvi/` on the console.

## More

- [MODS.md](menu/docs/MODS.md): install mods that were made for the PC version, and which ones we tested
- [THEMES.md](base/docs/THEMES.md): your own colours and pictures, without programming
- [MUSIC.md](base/docs/MUSIC.md): your own songs and radio stations
- [FORKING.md](base/docs/FORKING.md): make your own menu, with an example, and keep it up to date
- [API.md](base/docs/API.md): what a page or feature can use
- [OFFSETS.md](base/docs/OFFSETS.md): game addresses, and supporting another game version
- [LOADER.md](base/docs/LOADER.md): how the menu gets into the game
- [RENDERING.md](base/docs/RENDERING.md): how it is drawn
- [HTTP_API.md](base/docs/HTTP_API.md): using the menu from an app, a web page or a script
- [EXTERNAL_INPUT.md](base/docs/EXTERNAL_INPUT.md): playing with a program instead of a controller
- [NATIVES.md](base/docs/NATIVES.md) and [HOOKS.md](base/docs/HOOKS.md): facts about the game
