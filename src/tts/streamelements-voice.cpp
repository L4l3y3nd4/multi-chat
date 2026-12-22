#include "streamelements-voice.hpp"

// minimp3 (CC0, third_party/minimp3-LICENSE.txt): código ajeno, sin los avisos del proyecto.
#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif
#define MINIMP3_FLOAT_OUTPUT
#define MINIMP3_IMPLEMENTATION
#include "third_party/minimp3.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>

#include <algorithm>
#include <mutex>

namespace tts::streamelements {

namespace {
struct Voice {
	const char *id, *label;
};
// Las de Amazon Polly que StreamElements ofrece, primero las de español.
const Voice kVoices[] = {
	{"Enrique", "Enrique (español de España)"},  {"Conchita", "Conchita (español de España)"},
	{"Lucia", "Lucía (español de España)"},      {"Miguel", "Miguel (español de EE. UU.)"},
	{"Penelope", "Penélope (español de EE. UU.)"}, {"Lupe", "Lupe (español de EE. UU.)"},
	{"Mia", "Mia (español de México)"},          {"Brian", "Brian (English UK)"},
	{"Amy", "Amy (English UK)"},                 {"Emma", "Emma (English UK)"},
	{"Joanna", "Joanna (English US)"},           {"Matthew", "Matthew (English US)"},
	{"Justin", "Justin (English US)"},           {"Ricardo", "Ricardo (português do Brasil)"},
	{"Vitoria", "Vitória (português do Brasil)"},
};

std::mutex keyMutex;
QString currentKey;
} // namespace

bool isVoice(const QString &voiceId)
{
	return voiceId.startsWith(kPrefix) && voiceId.size() > kPrefix.size();
}

QString voiceName(const QString &voiceId)
{
	return isVoice(voiceId) ? voiceId.mid(kPrefix.size()) : QString();
}

std::vector<VoiceInfo> voices()
{
	std::vector<VoiceInfo> out;
	for (const Voice &v : kVoices)
		out.push_back({kPrefix + QString::fromLatin1(v.id), QStringLiteral("StreamElements: ") + QString::fromUtf8(v.label)});
	return out;
}

QString keyFromJwt(const QString &jwtOrKey)
{
	const QString text = jwtOrKey.trimmed();
	const QStringList parts = text.split('.');
	if (parts.size() != 3)
		return text;
	const QByteArray payload = QByteArray::fromBase64(parts.at(1).toLatin1(),
							   QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
	return QJsonDocument::fromJson(payload).object().value("authToken").toString();
}

std::string speechUrl(const QString &voiceName, const QString &text, const QString &key)
{
	return "https://api.streamelements.com/kappa/v2/speech?voice=" +
	       QUrl::toPercentEncoding(voiceName).toStdString() + "&text=" +
	       QUrl::toPercentEncoding(text.left(500)).toStdString() + "&key=" +
	       QUrl::toPercentEncoding(key).toStdString();
}

PcmBuffer decodeMp3(const std::string &data)
{
	PcmBuffer out;
	mp3dec_t dec;
	mp3dec_init(&dec);
	std::vector<float> frame(MINIMP3_MAX_SAMPLES_PER_FRAME);
	const auto *bytes = reinterpret_cast<const uint8_t *>(data.data());
	std::size_t offset = 0;
	while (offset < data.size()) {
		mp3dec_frame_info_t info{};
		const int samples = mp3dec_decode_frame(&dec, bytes + offset, int(std::min<std::size_t>(data.size() - offset, 1 << 20)),
							 frame.data(), &info);
		if (info.frame_bytes <= 0)
			break; // nada más que decodificar
		offset += std::size_t(info.frame_bytes);
		if (samples <= 0 || info.channels <= 0 || info.hz <= 0)
			continue; // basura o etiqueta ID3 saltada
		if (out.sampleRate == 0) {
			out.sampleRate = uint32_t(info.hz);
			out.channels = uint32_t(std::min(info.channels, 2));
		}
		if (uint32_t(info.hz) != out.sampleRate)
			continue; // no cambia a mitad de un archivo de voz
		for (int i = 0; i < samples; ++i) {
			if (info.channels == 1 && out.channels == 2) {
				out.samples.push_back(frame[i]);
				out.samples.push_back(frame[i]);
			} else if (info.channels == 2 && out.channels == 1) {
				out.samples.push_back((frame[2 * i] + frame[2 * i + 1]) * 0.5f);
			} else {
				for (int c = 0; c < info.channels; ++c)
					out.samples.push_back(frame[i * info.channels + c]);
			}
		}
	}
	if (out.samples.empty())
		return {};
	return out;
}

void setKey(const QString &key)
{
	std::lock_guard<std::mutex> lock(keyMutex);
	currentKey = key;
}

QString key()
{
	std::lock_guard<std::mutex> lock(keyMutex);
	return currentKey;
}

} // namespace tts::streamelements
