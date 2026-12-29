# Guide download view

The list behind Active Downloads in the Guide. It shows each download with its progress, speed and time left, and can pause, resume or remove it. The parts of a game are one entry.

The background downloader (`BackgroundDownload/`) loads it from `Hdd:\Download`. Omni360 carries `GuideDownloadView.xex` inside its own XEX and writes it there.

## Building it

`GuideDownloadView.xex` is checked in, because Visual Studio can't build it. After a change to the source:

1. Set `XDK` to a folder with the XDK's `common` and `dev` folders, and `EXUI` to `exui`, which compiles `scene.xui`. It isn't public yet. The XDK's own `xui2bin` can't stand in for it: it writes an older format that system version 17559 refuses.
2. Run `sh build.sh <folder>`. It needs Wine.

The source comes from [background-downloader-xenon](https://github.com/tuxuser/background-downloader-xenon), as `BackgroundDownload/` does, and is under the same license.
