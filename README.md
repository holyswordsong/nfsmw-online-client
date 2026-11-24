# Most Wanted Online

Client plugins for Need for Speed: Most Wanted (2005), Windows PC patch 1.3.

- **nfsmw-online.asi** connects the original Online menu to the community server configured in [nfsmw-online.ini](nfsmw-online.ini).
- **nfsmw-race-bots.asi** adds online race bots, record ghosts and non-contact racing.

## Build

Open an **x86 Native Tools Command Prompt for Visual Studio** with MSVC and the Windows SDK installed. Run the following command from the repository directory.

```bat
build.cmd
```

Copy both ASI files from `build` and the supplied `nfsmw-online.ini` into the game's `scripts` folder. Install the Win32 ASI loader if your game does not already have one.

[Community server and controls](https://nfsmw.swordsong.ru/download?lang=en) · [Ultimate ASI Loader v9.7.4 by ThirteenAG](https://github.com/ThirteenAG/Ultimate-ASI-Loader/tree/v9.7.4)

## License

[MIT](LICENSE)
