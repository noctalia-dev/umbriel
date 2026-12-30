#include "server/ipc/live_effect_inputs.h"

#include "output/output.h"
#include "output/output_topology.h"
#include "scene/effect_registry.h"
#include "server/ipc/connection.h"
#include "server/ipc/reply.h"
#include "wlr.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <nlohmann/json.hpp>
#include <utility>

namespace umbriel {

  namespace {
    constexpr size_t kMaxRequestSize = 4096;
    constexpr int kFreshnessMs = 250;
  } // namespace

  std::optional<EffectAudio> parseAudioSpectrum(const nlohmann::json& request) {
    if (!request.is_object()
        || request.size() != 3
        || !request.contains("cmd")
        || request["cmd"] != "effect-audio"
        || !request.contains("version")
        || !request["version"].is_number_integer()
        || request["version"] != 2
        || !request.contains("bands")
        || !request["bands"].is_array()
        || request["bands"].size() != FX_AUDIO_BANDS) {
      return std::nullopt;
    }
    EffectAudio audio{};
    for (size_t i = 0; i < FX_AUDIO_BANDS; ++i) {
      const auto& band = request["bands"][i];
      if (!band.is_number()) {
        return std::nullopt;
      }
      const double value = band.get<double>();
      if (std::isnan(value) || value < 0.0 || value > 1.0) {
        return std::nullopt;
      }
      audio[i] = static_cast<float>(value);
    }
    audio[FX_AUDIO_BANDS] = 1.0F;
    return audio;
  }

  std::optional<LiveEffectUniforms> parseLiveEffectUniforms(const nlohmann::json& request) {
    if (!request.is_object()
        || request.size() != 5
        || !request.contains("cmd")
        || !request["cmd"].is_string()
        || request["cmd"] != "effect-uniforms"
        || !request.contains("version")
        || !request["version"].is_number_integer()
        || request["version"] != 1
        || !request.contains("kind")
        || !request["kind"].is_string()
        || request["kind"] != "screen"
        || !request.contains("output")
        || !request["output"].is_string()
        || !request.contains("uniforms")
        || !request["uniforms"].is_array()) {
      return std::nullopt;
    }
    LiveEffectUniforms snapshot;
    snapshot.output = request["output"].get<std::string>();
    if (snapshot.output.empty()
        || snapshot.output.size() > 128
        || request["uniforms"].empty()
        || request["uniforms"].size() > kMaxLiveEffectUniforms) {
      return std::nullopt;
    }

    for (const auto& item : request["uniforms"]) {
      if (!item.is_object()
          || item.size() != 3
          || !item.contains("name")
          || !item["name"].is_string()
          || !item.contains("type")
          || !item["type"].is_string()
          || !item.contains("value")) {
        return std::nullopt;
      }
      const auto& name = item["name"].get_ref<const std::string&>();
      const auto& type = item["type"].get_ref<const std::string&>();
      if (name.empty()
          || name.size() >= FX_UNIFORM_NAME_MAX
          || name.starts_with("umbriel_")
          || (!std::isalpha(static_cast<unsigned char>(name[0])) && name[0] != '_')
          || !std::ranges::all_of(name.substr(1), [](unsigned char c) { return std::isalnum(c) || c == '_'; })) {
        return std::nullopt;
      }
      for (size_t i = 0; i < snapshot.count; ++i) {
        if (name == snapshot.uniforms[i].name) {
          return std::nullopt;
        }
      }
      enum fx_uniform_type kind = FX_UNIFORM_FLOAT;
      unsigned components = 1;
      if (type == "vec2") {
        kind = FX_UNIFORM_VEC2;
        components = 2;
      } else if (type == "vec3") {
        kind = FX_UNIFORM_VEC3;
        components = 3;
      } else if (type == "vec4") {
        kind = FX_UNIFORM_VEC4;
        components = 4;
      } else if (type != "float") {
        return std::nullopt;
      }
      const auto& value = item["value"];
      if (components == 1 ? !value.is_number() : (!value.is_array() || value.size() != components)) {
        return std::nullopt;
      }
      fx_uniform& uniform = snapshot.uniforms[snapshot.count];
      std::ranges::copy(name, uniform.name);
      uniform.type = kind;
      uniform.count = 1;
      for (unsigned i = 0; i < components; ++i) {
        const auto& component = components == 1 ? value : value[i];
        if (!component.is_number()) {
          return std::nullopt;
        }
        const double number = component.get<double>();
        if (!std::isfinite(number)
            || number < -std::numeric_limits<float>::max()
            || number > std::numeric_limits<float>::max()) {
          return std::nullopt;
        }
        uniform.floats[i] = static_cast<float>(number);
      }
      ++snapshot.count;
    }
    return snapshot;
  }

  LiveEffectInputs::LiveEffectInputs(
      EffectRegistry& effects, const OutputTopology& topology, std::function<bool()> visible
  )
      : m_effects(effects), m_topology(topology), m_visible(std::move(visible)) {}

  std::string LiveEffectInputs::handle(IpcConnection& connection, const Request& request) {
    const bool feedsUniforms = std::ranges::contains(m_uniforms, &connection, &UniformProducer::connection);
    if (feedsUniforms || request.command == IpcCommand::EffectUniforms) {
      return uniforms(connection, request);
    }
    return audio(connection, request);
  }

  bool LiveEffectInputs::owns(const IpcConnection& connection) const {
    return m_audio == &connection || std::ranges::contains(m_uniforms, &connection, &UniformProducer::connection);
  }

  void LiveEffectInputs::forget(const IpcConnection& connection) {
    if (m_audio == &connection) {
      dropAudio();
    }
    const auto producer = std::ranges::find(m_uniforms, &connection, &UniformProducer::connection);
    if (producer != m_uniforms.end()) {
      Output& output = *producer->output;
      m_uniforms.erase(producer);
      m_effects.setLiveUniforms(output, std::nullopt);
    }
  }

  void LiveEffectInputs::forget(const Output& output) {
    const auto producer = std::ranges::find(m_uniforms, &output, &UniformProducer::output);
    if (producer != m_uniforms.end()) {
      producer->connection->closeAfterReply();
      m_uniforms.erase(producer);
    }
  }

  void LiveEffectInputs::dropAudio() {
    m_audio = nullptr;
    m_effects.setAudio({});
  }

  std::string LiveEffectInputs::uniforms(IpcConnection& connection, const Request& request) {
    const auto snapshot = parseLiveEffectUniforms(request.json);
    const auto owned = std::ranges::find(m_uniforms, &connection, &UniformProducer::connection);
    if (request.size > kMaxRequestSize) {
      return ipcError("live effect request too long").dump();
    }
    if (!snapshot) {
      return ipcError("malformed live effect request").dump();
    }
    if (owned != m_uniforms.end() && snapshot->output != owned->output->wlr()->name) {
      return ipcError("live effect producer cannot change outputs").dump();
    }
    if (connection.pipelined() || request.otherRole || m_audio == &connection) {
      return ipcError("live effect input not allowed on this connection").dump();
    }
    if (!m_visible()) {
      return ipcError("live effect input unavailable while locked or inactive").dump();
    }
    const auto target = std::ranges::find_if(m_topology.all(), [&](const auto& output) {
      return output->wlr()->name != nullptr && snapshot->output == output->wlr()->name && output->wlr()->enabled;
    });
    if (target == m_topology.all().end()) {
      return ipcError("unknown or disabled output").dump();
    }
    Output& output = **target;
    if (owned == m_uniforms.end()) {
      if (std::ranges::contains(m_uniforms, &output, &UniformProducer::output)) {
        return ipcError("live effect input already owned").dump();
      }
      m_uniforms.push_back({.connection = &connection, .output = &output});
      connection.keepOpen();
      connection.limitInput(kMaxRequestSize);
    }
    if (!connection.setDeadline(kFreshnessMs)) {
      forget(connection);
      connection.closeAfterReply();
      return ipcError("live effect input deadline failed").dump();
    }
    m_effects.setLiveUniforms(output, snapshot);
    return ipcOk(true).dump();
  }

  std::string LiveEffectInputs::audio(IpcConnection& connection, const Request& request) {
    const auto spectrum = parseAudioSpectrum(request.json);
    const char* error = nullptr;
    if (!spectrum) {
      error = "malformed audio request";
    } else if (request.size > kMaxRequestSize) {
      error = "audio request too long";
    } else if (connection.pipelined()) {
      error = "audio request sent before the previous reply";
    } else if (request.otherRole) {
      error = "audio not allowed on this connection";
    } else if (!m_visible()) {
      error = "audio unavailable while the session is locked or inactive";
    }
    if (error != nullptr) {
      if (m_audio == &connection) {
        dropAudio();
        connection.closeAfterReply();
      }
      return ipcError(error).dump();
    }
    if (m_audio != nullptr && m_audio != &connection) {
      return ipcError("audio producer already connected").dump();
    }
    m_audio = &connection;
    connection.keepOpen();
    connection.limitInput(kMaxRequestSize);
    m_effects.setAudio(*spectrum);
    if (!connection.setDeadline(kFreshnessMs)) {
      dropAudio();
      connection.closeAfterReply();
      return ipcError("audio feed could not start").dump();
    }
    return ipcOk(true).dump();
  }

} // namespace umbriel
