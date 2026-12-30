#pragma once

#include "core/ipc_commands.h"
#include "scene/effect_audio.h"
#include "scene/live_effect_uniforms.h"

#include <cstddef>
#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <vector>

namespace umbriel {

  class EffectRegistry;
  class IpcConnection;
  class Output;
  class OutputTopology;

  std::optional<EffectAudio> parseAudioSpectrum(const nlohmann::json& request);
  std::optional<LiveEffectUniforms> parseLiveEffectUniforms(const nlohmann::json& request);

  // Which connection feeds the audio spectrum and which feeds each output's live uniforms. The effects lose an input
  // when its producer leaves or stays silent past the freshness deadline.
  class LiveEffectInputs {
  public:
    struct Request {
      const nlohmann::json& json;
      // What the request names, if any command.
      std::optional<IpcCommand> command;
      size_t size;
      // The connection is also used for something an input producer cannot share it with.
      bool otherRole;
    };

    // `visible` is whether the session draws frames for its user.
    LiveEffectInputs(EffectRegistry& effects, const OutputTopology& topology, std::function<bool()> visible);

    // The reply to a request from a producer, whatever it names, and to one that asks to become a producer.
    std::string handle(IpcConnection& connection, const Request& request);
    bool owns(const IpcConnection& connection) const;
    void forget(const IpcConnection& connection);
    // The output is going away, so its producer has nothing left to feed.
    void forget(const Output& output);

  private:
    struct UniformProducer {
      IpcConnection* connection;
      Output* output;
    };

    std::string uniforms(IpcConnection& connection, const Request& request);
    std::string audio(IpcConnection& connection, const Request& request);
    void dropAudio();

    EffectRegistry& m_effects;
    const OutputTopology& m_topology;
    std::function<bool()> m_visible;
    const IpcConnection* m_audio = nullptr;
    std::vector<UniformProducer> m_uniforms;
  };

} // namespace umbriel
