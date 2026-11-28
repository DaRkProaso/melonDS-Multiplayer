# melonDS Multiplayer

Play DS games online with 2-4 friends, including DS Download Play and local wireless.

No ROMs, BIOS, or firmware files are included. You need your own dumps.

## What it does
- Host and join rooms with a 4-digit code or the public lobby list (optional password)
- Works over the internet without port forwarding or Hamachi in most setups
- 2-4 players on Windows and macOS (Apple Silicon, experimental)

## Setup

1. Download the zip for your OS from [Releases](https://github.com/hydr0fx/melonDS-Multiplayer/releases) and extract it:
   - Windows: `melonDS-Multiplayer-Windows.zip`
   - macOS (Apple Silicon, experimental): `melonDS-Multiplayer-macOS.zip`
2. Put `bios7.bin`, `bios9.bin`, `firmware.bin`, and your `.nds` ROM into the `BIOS and ROM` folder. Everyone needs the exact same files.
3. Start the emulator:
   - Windows: open `melonDS.exe`
   - macOS (experimental): open `melonDS.app` (if macOS blocks it, right-click -> Open, or run `xattr -cr melonDS.app` in Terminal)
4. Go to **Multiplayer** in the menu bar:

![Multiplayer Menu](docs/menu.png)

5. **To host:** click **Host Room...**, pick your ROM, and click **Create Room**:

![Host Room](docs/host.png)

6. Send the Room ID to your friends, wait for them to join, and hit **Start Game**:

![Host Lobby](docs/lobby.png)

7. **To join:** click **Join Room...**, enter the Room ID (or double-click a public room), and click **Join**:

![Join Room](docs/join.png)

8. For Download Play games, the host starts multiplayer in-game and everyone else opens DS Download Play from the DS menu.

## Notes
- On laptops/MacBooks, plug in power and turn off battery saver so it stays at full speed.
- Allow melonDS in your firewall if prompted.

## Disclaimer
Unofficial fork of [melonDS](https://github.com/melonDS-emu/melonDS), not affiliated with Nintendo. Licensed under GPLv3 ([LICENSE](LICENSE)).
