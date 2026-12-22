#pragma once

#include "speech-backend.hpp"

namespace tts {

// The system synthesizer plus StreamElements voices ("se:…", see streamelements-voice.hpp),
// falling back to the system voice when StreamElements fails or has no key.
std::unique_ptr<SpeechBackend> createVoiceBackend();

} // namespace tts
