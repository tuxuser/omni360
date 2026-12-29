# Background downloader

Downloads files while a game or any other app runs, and shows them in the Guide's Active Downloads. It is compiled into the Guide plugin (`GuidePlugin/`), so any app or plugin on the console can use it while that's loaded. Omni360's own Queue uses it too (`src/BackgroundTransfer.cpp`).

## What it needs

- System version 17559, and DashLaunch, which loads the Guide plugin.
- **Settings → General → Xbox Guide** with Omni360 Home or Count time played on, and Omni360 started once since the console turned on. Omni360 loads the plugin.
- `GuideDownloadView.xex` in `Hdd:\Download`, for the list in the Guide. Omni360 puts it there when it loads the plugin. Its source is in `GuideDownloadView/`. Without it, the plugin uses `Guide.MP.Download.xex` from Microsoft in the same folder. Downloads work without either.

While the plugin is loaded, Active Downloads shows this queue and not Xbox Live's own downloads. After a restart, unfinished downloads carry on from where they stopped once the plugin is loaded, if the server supports it.

## Using it from another app or plugin

Copy `include/background_download.h` into your project. The comment at its top is a complete example.

## Where it comes from

The sources are copied from [background-downloader-xenon](https://github.com/tuxuser/background-downloader-xenon) at commit `b81b52e`, which is under the MIT license (`LICENSE-MIT`) or Apache-2.0 (`LICENSE-APACHE`), whichever you prefer. They are unmodified, but they build with Omni360's copy of BearSSL (`SSL/`). `trust_anchors.cpp` is generated in that project, and its tests are there.

`openssl_code.inc` is ChaCha20 and Poly1305 code from [OpenSSL](https://www.openssl.org) 3.5.4 (Apache-2.0, `third_party/openssl/LICENSE.txt`), assembled by `tools/update_openssl_code.sh` from the sources in `third_party/openssl`.
