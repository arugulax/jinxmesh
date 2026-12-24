#pragma once

#include "graphics/map/TileService.h"
#include <functional>

#if defined(ARDUINO_ARCH_ESP32) && !defined(CONFIG_IDF_TARGET_ESP32P4)
#include "HTTPClient.h"
#include "WiFiClient.h"
#include "graphics/map/TlsRoots.h"

class URLService : public ITileService
{
  public:
    using Callback = std::function<bool(const char *name, void *img, size_t len)>;

    URLService(Callback cb = nullptr);
    bool load(const char *name, void *img) override;
    bool isAsync() const override { return true; }
    lv_image_dsc_t *loadRaw(const char *name) override;
    virtual ~URLService();

  private:
    Callback saveCB = nullptr;
    // before http: http stops its client when it goes, so the clients must still be there then.
    // https tiles are checked against the roots of TlsRoots.h; http tiles go over plain TCP as before
    tlsroots::Client tls;
    WiFiClient plain;
    HTTPClient http;
};

#endif