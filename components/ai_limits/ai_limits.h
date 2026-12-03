#pragma once
#include "esphome/core/component.h"
#include "esphome/components/smart_display/plugin_api.h"

namespace esphome::ai_limits {

// A tile that waits for the answers of the history it asked for.
class HistoryListener {
 public:
  virtual ~HistoryListener() = default;
  virtual void on_history(uint32_t re, bool ok, JsonObjectConst result) = 0;
};

// The plugin: an ESPHome component and a tessera::Plugin. It registers the tile type in setup() and hands the answers
// of Home Assistant's statistics to the tiles that asked.
class AiLimits : public Component, public tessera::Plugin {
 public:
  void setup() override;
  float get_setup_priority() const override { return setup_priority::DATA; }
  void on_message(JsonObjectConst message) override;

  void listen(HistoryListener *listener);
  void forget(HistoryListener *listener);

 private:
  HistoryListener *listeners_[16]{};
};

}  // namespace esphome::ai_limits
