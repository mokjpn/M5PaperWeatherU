#pragma once

// This file adds a DataWrapper specialization for the ESP32 SPIFFS fs::SPIFFSFS
// so that LovyanGFX's DataWrapperT<fs::SPIFFSFS> can be instantiated.

#include <SPIFFS.h>
#include <cstdint>
#include <cstring>
#include <string>
// DataWrapper is provided by LovyanGFX under lgfx/v1/misc
#include <lgfx/v1/misc/DataWrapper.hpp>

namespace lgfx
{
 inline namespace v1
 {

  template <>
  struct DataWrapperT<fs::SPIFFSFS> : public DataWrapper
  {
    DataWrapperT(fs::SPIFFSFS* fs = nullptr) : DataWrapper(), _fs(fs), _file()
    {
      need_transaction = true;
    }

    bool open(const char* path) override
    {
      // SPIFFS::open returns fs::File
      if (!_fs) return false;
      const char* p = path ? path : "";
      // Ensure path starts with '/'. LovyanGFX may pass either "icons/foo.png" or "/icons/foo.png".
      if (p[0] == '/') {
        _file = _fs->open(p, FILE_READ);
      } else {
        std::string sp = "/";
        sp += p;
        _file = _fs->open(sp.c_str(), FILE_READ);
      }
      return bool(_file);
    }

    int read(uint8_t *buf, uint32_t len) override
    {
      if (! _file) return 0;
      size_t r = _file.read(buf, len);
      return (int)r;
    }

    void skip(int32_t offset) override
    {
      if (! _file) return;
      _file.seek(_file.position() + offset);
    }

    bool seek(uint32_t offset) override
    {
      if (! _file) return false;
      return _file.seek(offset);
    }

    void close(void) override
    {
      if (_file) {
        _file.close();
      }
    }

    int32_t tell(void) override
    {
      if (! _file) return -1;
      return (int32_t)_file.position();
    }

  protected:
    fs::SPIFFSFS* _fs;
    fs::File _file;
  };

 }
}
