#!/bin/sh
# Builds GuideDownloadView.xex into the directory given as the first argument.
set -e
out=$(realpath "$1")
cd "$(dirname "$0")"
X=$(realpath "${XDK:-../XDKSetupXenon21256.17}")
if [ -z "$WINEPREFIX" ]; then
    WINEPREFIX=$(mktemp -d)
    trap 'rm -r "$WINEPREFIX"' EXIT
fi
WINEPATH="Z:$X/common/XDK/bin/win32;Z:$X/dev/XDK/bin/win32"
INCLUDE="Z:$X/dev/XDK/include/xbox;Z:$X/common/XDK/include/xbox"
LIB="Z:$X/dev/XDK/lib/xbox;Z:$X/common/XDK/lib/xbox"
WINEDLLOVERRIDES="mshtml="
WINEDEBUG=-all
export WINEPREFIX WINEPATH INCLUDE LIB WINEDLLOVERRIDES WINEDEBUG
D="$X/dev/XDK/bin/win32"
wine "$D/cl.exe" /nologo /c /O2 /MT /W4 /WX /GR- /D_XBOX /DNDEBUG /I../background_download/include /I../BackgroundDownload/include "/FoZ:$out/" plugin.cpp view_app.cpp download_list.cpp
"${EXUI:-exui}" compile scene.xui --xur-version 8 -o "$out/scene.xur" # xui2bin of the XDK writes version 5, which xam refuses.
wine "$D/link.exe" /nologo /dll /entry:_DllMainCRTStartup /include:XboxKrnlBuildNumber /align:128,4096 \
    /ignore:4089 /opt:ref /xex:no "/out:Z:$out/GuideDownloadView.dll" "Z:$out/plugin.obj" "Z:$out/view_app.obj" "Z:$out/download_list.obj" \
    xapilib.lib xboxkrnl.lib libcmt.lib
config="$PWD/xex.xml"
(cd "$out"; wine "$X/common/XDK/bin/win32/imagexex.exe" /nologo "/config:Z:$config" /out:GuideDownloadView.xex GuideDownloadView.dll)
