# Most Wanted Online

Client plugins for Need for Speed: Most Wanted (2005), Windows PC patch 1.3.

- **nfsmw-online.asi** connects the original Online menu to the community server configured in [nfsmw-online.ini](nfsmw-online.ini).
- **nfsmw-race-bots.asi** adds online race bots, record ghosts and non-contact racing.

## Ghost controls

Press **Ctrl+F8** during a race to hide or show record ghosts and their names. Your run still records while ghosts are hidden. **F8** switches between WORLD and OVERLAY, or restores hidden ghosts. Both shortcuts show the current connection status.

## Racing across networks

The client uses the lobby relay for the initial connection and checks direct UDP separately for each pair of drivers. Direct UDP is enabled by default and shares your public IP address and UDP port with participating drivers in the room. To disable it, set `DirectUDP=0` under `[Server]` in `scripts/nfsmw-online.ini`. If the direct link stops responding, the client switches back to the TCP relay automatically.

## Build

Open an **x86 Native Tools Command Prompt for Visual Studio** with MSVC and the Windows SDK installed. Run the following command from the repository directory.

```bat
build.cmd
```

Copy both ASI files from `build` and the supplied `nfsmw-online.ini` into the game's `scripts` folder. Install the Win32 ASI loader if your game does not already have one.

[Community server and controls](https://nfsmw.swordsong.ru/download?lang=en) · [Ultimate ASI Loader v9.7.4 by ThirteenAG](https://github.com/ThirteenAG/Ultimate-ASI-Loader/tree/v9.7.4)

## License

[MIT](LICENSE)
