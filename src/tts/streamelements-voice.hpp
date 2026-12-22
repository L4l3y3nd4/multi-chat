#pragma once

// StreamElements voices (Amazon Polly through api.streamelements.com/kappa/v2/speech): the list
// shown in the voice menu, the key the request needs (taken from the StreamElements JWT) and
// the MP3 it returns turned into PCM. No network here: speech-backend-se.cpp asks for the audio.

#include "pcm.hpp"
#include "speech-backend.hpp"

#include <QString>

#include <string>
#include <vector>

namespace tts::streamelements {

// Voice ids in the voice menu are "se:<Name>", e.g. "se:Enrique".
inline const QString kPrefix = QStringLiteral("se:");
bool isVoice(const QString &voiceId);
QString voiceName(const QString &voiceId); // "se:Enrique" -> "Enrique"
std::vector<VoiceInfo> voices();

// The key StreamElements asks for: the "authToken" field inside the JWT that the dashboard shows
// (Account → Channels → Show secrets). Anything that is not a JWT is taken as the key itself.
// Empty when a JWT has no such field.
QString keyFromJwt(const QString &jwtOrKey);

// The request for a text (the text is cut at 500 characters).
std::string speechUrl(const QString &voiceName, const QString &text, const QString &key);

// MP3 to float PCM (mono or stereo, the file's sample rate); empty if it is not an MP3.
PcmBuffer decodeMp3(const std::string &data);

// The key the voice uses, set from the voice settings (any thread).
void setKey(const QString &key);
QString key();

} // namespace tts::streamelements
