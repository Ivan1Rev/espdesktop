#pragma once

// Saved layouts (fork add-on, phase P9): HTTP side. See layouts.cpp.
//
//   GET  /api/v1/layouts               list (names, sizes, thumbnails, active)
//   GET  /api/v1/layouts/<slot>        download the stored layout document
//   PUT  /api/v1/layouts/<slot>?name=  save the panel's current layout there
//   PUT  /api/v1/layouts/<slot>?name=&rename=1   rename only
//   PUT  /api/v1/layouts/<slot>?name=&import=1   store an uploaded layout file
//        (body application/vnd.espdesktop.panel-config)
//   POST /api/v1/layouts/<slot>/apply  switch to it
//   POST /api/v1/layouts/<slot>/delete delete it (the panel's web server does
//        not route the DELETE method)
// Mutating calls need the editor's X-EspDesktop-Epoch like every other
// configuration write (espdesktop_allow_web_write in device_reset.cpp).

#include "layouts_api.h"

namespace esphome::web_server_idf {
class AsyncWebServer;
}

namespace espdesktop::layouts {

#ifdef ESPDESKTOP_LAYOUTS
void register_endpoint(esphome::web_server_idf::AsyncWebServer &server);
#else
inline void register_endpoint(esphome::web_server_idf::AsyncWebServer &) {}
#endif

}  // namespace espdesktop::layouts
