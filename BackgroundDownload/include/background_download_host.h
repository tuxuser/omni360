// For a plugin that contains the downloader. Link it with background_download.lib
// and export this function in its .def file:
//
//     BgdlGetApi @100 NONAME
//
// BgdlLoad finds the plugin if background_download.h contains its name. Clients
// can also pass the name to BgdlLoadFrom.
#pragma once
#include "background_download.h"

#ifdef __cplusplus
extern "C" {
#endif

// Starts the downloader. DllMain can call it. The plugin must remain loaded
// after TRUE, because xam then refers to it. Returns FALSE if another module
// runs the downloader or if the system version is not 17559. A plugin with other
// functions can then continue without it.
BOOL BgdlStart(void);

const BGDL_API* BgdlGetApi(DWORD version);

#ifdef __cplusplus
}
#endif
