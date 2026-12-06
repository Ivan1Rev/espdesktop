#include <fstream>
#include <iostream>
#include "companion_protocol_generated.h"

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  std::ifstream input(argv[1]);
  ArduinoJson::JsonDocument fixtures;
  if (!input || deserializeJson(fixtures, input)) return 2;
  for (ArduinoJson::JsonObjectConst fixture : fixtures.as<ArduinoJson::JsonArrayConst>()) {
    const std::string state = fixture["state"];
    const auto session = state == "connected" ? companion_protocol::SessionState::CONNECTED :
      state == "pairing" ? companion_protocol::SessionState::PAIRING : companion_protocol::SessionState::AUTHENTICATING;
    const auto direction = std::string(fixture["direction"]) == "mac_to_panel" ?
      companion_protocol::Direction::MAC_TO_PANEL : companion_protocol::Direction::PANEL_TO_MAC;
    const auto decoded = companion_protocol::decode(fixture["message"].as<ArduinoJson::JsonObjectConst>(), direction, session);
    if (decoded.has_value() != fixture["valid"].as<bool>()) {
      std::cerr << fixture["name"].as<const char *>() << " failed\n";
      return 1;
    }
    if (decoded && std::string(fixture["name"].as<const char *>()) == "catalogue page") {
      const auto &items = std::get<companion_protocol::CataloguePage>(*decoded).items;
      if (items.size() != 2 || items[0].obsState || items[0].obsDetail || items[0].obsAvailable ||
          items[1].obsState != "take_ready" || items[1].obsDetail != "BRB" || items[1].obsAvailable != true) return 1;
    }
    if (decoded && std::string(fixture["name"].as<const char *>()) == "catalogue page with Apple Shortcuts colours") {
      const auto &items = std::get<companion_protocol::CataloguePage>(*decoded).items;
      if (items.size() != 2 || items[0].shortcutColor != 0xFF6363 || items[1].shortcutColor != 0) return 1;
    }
    // Spotify pop-up fork: appended optional now_playing and auth.accepted fields.
    if (decoded && std::string(fixture["name"].as<const char *>()) == "now playing with liked, up next and total") {
      const auto &playing = std::get<companion_protocol::NowPlaying>(*decoded);
      if (!playing.liked || !*playing.liked || !playing.upNext || playing.upNext->size() != 2 ||
          (*playing.upNext)[0].id != "q1" || (*playing.upNext)[0].title != "Song 1" ||
          !(*playing.upNext)[0].durationMs || *(*playing.upNext)[0].durationMs != 180001 ||
          (*playing.upNext)[1].durationMs || playing.upNextTotal != 42u) return 1;
    }
    if (decoded && std::string(fixture["name"].as<const char *>()) == "now playing") {
      const auto &playing = std::get<companion_protocol::NowPlaying>(*decoded);
      if (playing.liked || playing.upNext || playing.upNextTotal) return 1;  // stock payloads stay valid
    }
    if (decoded && std::string(fixture["name"].as<const char *>()) == "auth accepted with pop-up features and artwork side") {
      const auto &accepted = std::get<companion_protocol::AuthAccepted>(*decoded);
      if (!accepted.features || accepted.features->size() != 1 ||
          accepted.features->front() != "now_playing_popup" || accepted.artworkSide != 220u) return 1;
    }
  }
  companion_protocol::SystemMetrics metrics;
  metrics.generation = 1;
  metrics.cpuUsagePercent = 10;
  metrics.memoryUsagePercent = 20;
  metrics.storageUsagePercent = 30;
  metrics.storageDevices.emplace();
  metrics.storageDevices->push_back({"external", "External drive", 42});
  ArduinoJson::JsonDocument storage;
  companion_protocol::encode(storage.to<ArduinoJson::JsonObject>(), metrics);
  const auto storageRoundtrip = companion_protocol::decode(storage.as<ArduinoJson::JsonObjectConst>(),
    companion_protocol::Direction::MAC_TO_PANEL, companion_protocol::SessionState::CONNECTED);
  if (!storageRoundtrip) return 1;
  const auto &devices = std::get<companion_protocol::SystemMetrics>(*storageRoundtrip).storageDevices;
  if (!devices || devices->size() != 1 || devices->front().usagePercent != 42) return 1;
  companion_protocol::ActionInvoke command;
  command.requestId = "quoted-request";
  command.kind = "action";
  command.actionId = "com.example.\\quoted\"app";
  ArduinoJson::JsonDocument encoded;
  companion_protocol::encode(encoded.to<ArduinoJson::JsonObject>(), command);
  std::string wire;
  serializeJson(encoded, wire);
  ArduinoJson::JsonDocument received;
  if (deserializeJson(received, wire)) return 1;
  const auto roundtrip = companion_protocol::decode(received.as<ArduinoJson::JsonObjectConst>(),
    companion_protocol::Direction::PANEL_TO_MAC, companion_protocol::SessionState::CONNECTED);
  if (!roundtrip || std::get<companion_protocol::ActionInvoke>(*roundtrip).actionId != command.actionId) return 1;

  // Spotify pop-up fork: the largest now_playing the contract allows (every
  // text field at its byte limit, ten up-next rows, each text byte a quote or
  // backslash so JSON escaping doubles it) still fits one text frame. Control
  // characters (escaped to six bytes) are the Companion's job to strip.
  {
    const auto escaped = [](size_t bytes) {
      std::string text;
      for (size_t i = 0; i < bytes; ++i) text += (i % 2) ? '"' : '\\';
      return text;
    };
    companion_protocol::NowPlaying largest;
    largest.generation = UINT32_MAX;
    largest.applicationIdentifier = escaped(256);
    largest.applicationName = escaped(256);
    largest.contentIdentifier = escaped(256);
    largest.title = escaped(256);
    largest.artist = escaped(256);
    largest.album = escaped(256);
    largest.state = "unavailable";
    largest.durationMs = 86399999.5;
    largest.positionMs = 86399999.5;
    largest.playbackRate = -15.999999;
    largest.hasArtwork = true;
    largest.artworkSHA256 = std::string(64, 'f');
    largest.liked = false;
    largest.upNext.emplace();
    for (int i = 0; i < 10; ++i)
      largest.upNext->push_back({escaped(32), escaped(128), escaped(128), 86399999.5});
    largest.upNextTotal = 100000;
    ArduinoJson::JsonDocument document;
    companion_protocol::encode(document.to<ArduinoJson::JsonObject>(), largest);
    std::string text;
    serializeJson(document, text);
    if (text.size() > COMPANION_MAXIMUM_TEXT_FRAME_BYTES) {
      std::cerr << "largest now_playing is " << text.size() << " bytes\n";
      return 1;
    }
    ArduinoJson::JsonDocument parsed;
    if (deserializeJson(parsed, text)) return 1;
    const auto decodedLargest = companion_protocol::decode(parsed.as<ArduinoJson::JsonObjectConst>(),
      companion_protocol::Direction::MAC_TO_PANEL, companion_protocol::SessionState::CONNECTED);
    if (!decodedLargest || std::get<companion_protocol::NowPlaying>(*decodedLargest).upNext->size() != 10) return 1;
    std::cout << "largest now_playing: " << text.size() << " of " << COMPANION_MAXIMUM_TEXT_FRAME_BYTES << " bytes\n";
  }
  std::cout << fixtures.size() << " shared Companion protocol fixtures passed\n";
}
