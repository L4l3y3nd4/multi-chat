// Pruebas de la lectura del chat en voz alta (sin OBS ni sintetizador de voz).

#include "../src/chat/message.hpp"
#include "../src/tts/bounded-queue.hpp"
#include "../src/tts/notification-sound.hpp"
#include "../src/tts/pcm.hpp"
#include "../src/tts/speech-text.hpp"
#include "../src/tts/voice-engine.hpp"
#include "../src/tts/voice-settings.hpp"
#include "../src/tts/voice-source.hpp"

#include <QElapsedTimer>
#include <QThread>
#include <QtTest/QtTest>

#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>

using namespace tts;

namespace {

SpeechOptions baseOptions()
{
	SpeechOptions o;
	o.includeAuthor = false;
	o.authorFormat = QStringLiteral("%1 dice: %2");
	o.allowedPlatforms = {"twitch", "youtube", "kick", "tiktok", "starvios"};
	o.maxLength = 0;
	return o;
}

QJsonObject message(const QString &text, const QString &author = QStringLiteral("Ana"),
		    const QString &platform = QStringLiteral("twitch"), const chat::MessageOptions &options = {})
{
	QJsonArray parts;
	if (!text.isEmpty())
		parts.append(chat::textPart(text));
	return chat::makeMessage(platform, "canal", author, parts, options);
}

// Sintetizador falso. Su estado sobrevive al motor para poder llamar a las funciones tarde,
// como puede hacer el sintetizador real.
struct FakeSpeech {
	struct Job {
		SpeechRequest request;
		SpeechBackend::PcmCallback onPcm;
		SpeechBackend::DoneCallback onDone;
	};
	std::mutex mutex;
	std::vector<Job> jobs;
	std::atomic<int> created{0};
	std::atomic<int> stops{0};
	// Milisegundos de audio que se entregan de golpe al empezar cada texto; -1 = nada.
	std::atomic<int> autoRenderMs{-1};

	int jobCount()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return int(jobs.size());
	}
	Job job(int index)
	{
		std::lock_guard<std::mutex> lock(mutex);
		return jobs.at(std::size_t(index));
	}
};

PcmBuffer silence(int ms, uint32_t channels = 1, uint32_t rate = 1000)
{
	PcmBuffer b;
	b.sampleRate = rate;
	b.channels = channels;
	b.samples.assign(std::size_t(ms) * rate / 1000 * channels, 0.25f);
	return b;
}

class FakeBackend : public SpeechBackend {
public:
	explicit FakeBackend(std::shared_ptr<FakeSpeech> state) : state_(std::move(state)) { ++state_->created; }
	void speak(const SpeechRequest &request, PcmCallback onPcm, DoneCallback onDone) override
	{
		{
			std::lock_guard<std::mutex> lock(state_->mutex);
			state_->jobs.push_back({request, onPcm, onDone});
		}
		if (state_->autoRenderMs >= 0) {
			onPcm(silence(state_->autoRenderMs));
			onDone();
		}
	}
	void stop() override { ++state_->stops; }

private:
	std::shared_ptr<FakeSpeech> state_;
};

uint64_t steadyNs()
{
	return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
				std::chrono::steady_clock::now().time_since_epoch())
				.count());
}

// Motor conectado al sintetizador falso, que guarda lo que sale.
struct Rig {
	struct Chunk {
		uint32_t frames;
		uint32_t rate;
		uint64_t timestampNs;
		qint64 wallMs;
	};
	std::shared_ptr<FakeSpeech> speech = std::make_shared<FakeSpeech>();
	std::mutex mutex;
	std::vector<Chunk> chunks;
	std::atomic<int> stalls{0};
	QElapsedTimer wall;
	std::unique_ptr<VoiceEngine> engine;

	explicit Rig(VoiceEngineConfig config = {})
	{
		wall.start();
		auto state = speech;
		config.backendFactory = [state] { return std::make_unique<FakeBackend>(state); };
		config.sink = [this](const AudioChunk &c) {
			std::lock_guard<std::mutex> lock(mutex);
			chunks.push_back({c.frames, c.sampleRate, c.timestampNs, wall.elapsed()});
		};
		config.clockNs = steadyNs;
		config.onStall = [this] { ++stalls; };
		engine = std::make_unique<VoiceEngine>(std::move(config));
	}
	uint64_t frames()
	{
		std::lock_guard<std::mutex> lock(mutex);
		uint64_t total = 0;
		for (const Chunk &c : chunks)
			total += c.frames;
		return total;
	}
	std::vector<Chunk> snapshot()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return chunks;
	}
};

template<typename Pred> bool waitFor(Pred pred, int timeoutMs = 5000)
{
	QElapsedTimer timer;
	timer.start();
	while (!pred()) {
		if (timer.elapsed() > timeoutMs)
			return false;
		QThread::msleep(2);
	}
	return true;
}

// The identity of a chat message, as the voice source queues it.
QJsonObject identity(const QString &source, const QString &id, const QString &authorId = QString(),
		     const QString &author = QString())
{
	return QJsonObject{{"source", source}, {"platform", "twitch"}, {"id", id}, {"authorId", authorId},
			   {"author", author}};
}

QJsonObject scoped(QJsonObject deletion, const QString &source)
{
	deletion.insert("source", source);
	return deletion;
}

std::shared_ptr<const PcmBuffer> sharedSilence(int ms)
{
	return std::make_shared<const PcmBuffer>(silence(ms));
}

VoiceEngineConfig fastConfig()
{
	VoiceEngineConfig config;
	config.gapMs = 0;
	return config;
}

// A PCM 16-bit WAV file in memory. `extraChunk` inserts a LIST chunk before "data", as many
// editors do; `dataSize` overrides the declared size of the data chunk (0 = the real one).
QByteArray wavFile(const std::vector<int16_t> &samples, uint16_t channels, uint32_t rate, uint16_t bits = 16,
		   bool extraChunk = false, uint32_t dataSize = 0)
{
	QByteArray out;
	QDataStream s(&out, QIODevice::WriteOnly);
	s.setByteOrder(QDataStream::LittleEndian);
	const uint32_t bytes = uint32_t(samples.size()) * 2;
	s.writeRawData("RIFF", 4);
	s << uint32_t(0); // size, patched below
	s.writeRawData("WAVE", 4);
	s.writeRawData("fmt ", 4);
	s << uint32_t(16) << uint16_t(1) << channels << rate << uint32_t(rate * channels * bits / 8)
	  << uint16_t(channels * bits / 8) << bits;
	if (extraChunk) {
		s.writeRawData("LIST", 4);
		s << uint32_t(4);
		s.writeRawData("INFO", 4);
	}
	s.writeRawData("data", 4);
	s << (dataSize ? dataSize : bytes);
	for (int16_t v : samples)
		s << v;
	const uint32_t riffSize = uint32_t(out.size()) - 8;
	QDataStream patch(&out, QIODevice::ReadWrite);
	patch.setByteOrder(QDataStream::LittleEndian);
	patch.skipRawData(4);
	patch << riffSize;
	return out;
}

float peakOf(const PcmBuffer &b)
{
	float peak = 0.0f;
	for (float v : b.samples)
		peak = std::max(peak, std::abs(v));
	return peak;
}

} // namespace

class TtsTest : public QObject {
	Q_OBJECT

private slots:
	// Voice sources saved before version 2 never stored "enabled" (OBS only saves values the user
	// changed), so they keep the old "off" default; new ones read aloud from the start.
	void voiceSourceDefaultsDependOnVersion()
	{
		QVERIFY(!voiceEnabledByDefault(0));
		QVERIFY(voiceEnabledByDefault(kVoiceSourceVersion));
		QCOMPARE(kVoiceSourceVersion, 2u);
	}

	// The global voice ("voice" in config.json) starts off until the user turns it on.
	void voiceSettingsDefaults()
	{
		const VoiceSettings v;
		QVERIFY(!v.enabled);
		QCOMPARE(v.mode, VoiceMode::Read);
		QCOMPARE(v.voice, QString());
		QCOMPARE(v.ratePercent, 50);
		QVERIFY(v.readAuthor);
		QVERIFY(!v.featuredOnly);
		QVERIFY(!v.supportOnly);
		QVERIFY(v.readsPlatform("twitch"));
		QVERIFY(v.readsPlatform("starvios"));
		QCOMPARE(v.maxLength, 200);
		QCOMPARE(v.soundFile, QString());
		QCOMPARE(v.soundCooldownMs, 1500);
		QCOMPARE(VoiceSettings::fromJson(QJsonObject()), v);
	}

	void supportOnlyReadsDonationsAndSubscriptions()
	{
		SpeechOptions options;
		options.allowedPlatforms = {"twitch", "youtube", "kick"};
		options.supportOnly = true;
		auto message = [](const char *platform, const char *kind, const char *text) {
			return QJsonObject{{"platform", platform}, {"kind", kind}, {"author", "Ana"},
					   {"parts", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}}};
		};
		// El chat normal no se lee.
		QVERIFY(speechTextForMessage(message("twitch", "chat", "hola"), options).isEmpty());
		// Donaciones y suscripciones, sí.
		QJsonObject superChat = message("youtube", "highlight", "gracias");
		superChat.insert("amount", "$5.00");
		QVERIFY(!speechTextForMessage(superChat, options).isEmpty());
		QJsonObject sub = message("twitch", "highlight", "");
		sub.insert("system", "Ana subscribed for 3 months");
		QVERIFY(!speechTextForMessage(sub, options).isEmpty());
		// Un canje de recompensa y un anuncio están destacados, pero no son apoyo.
		QJsonObject reward = message("kick", "highlight", "ya");
		reward.insert("systemKey", "Event.Reward");
		reward.insert("system", "Ana redeemed Hidratarse");
		QVERIFY(!isSupportMessage(reward));
		QVERIFY(speechTextForMessage(reward, options).isEmpty());
		QJsonObject announcement = message("twitch", "highlight", "aviso");
		announcement.insert("accent", "#9146ff");
		QVERIFY(speechTextForMessage(announcement, options).isEmpty());
		// Sin la opción, todo se lee como siempre.
		options.supportOnly = false;
		QVERIFY(!speechTextForMessage(message("twitch", "chat", "hola"), options).isEmpty());
		QVERIFY(!speechTextForMessage(reward, options).isEmpty());
	}

	void voiceSettingsRoundTripAndClamp()
	{
		VoiceSettings v;
		v.enabled = true;
		v.mode = VoiceMode::Both;
		v.voice = "com.apple.voice.Monica";
		v.ratePercent = 70;
		v.readAuthor = false;
		v.featuredOnly = true;
		v.supportOnly = true;
		v.mutedPlatforms = {"kick"};
		v.maxLength = 300;
		v.soundFile = "/tmp/ding.wav";
		v.soundCooldownMs = 0;
		QCOMPARE(VoiceSettings::fromJson(v.toJson()), v);
		QVERIFY(!v.readsPlatform("kick"));
		QVERIFY(v.readsPlatform("twitch"));
		QCOMPARE(v.toJson().value("mode").toString(), QString("both"));
		QVERIFY(v.toJson().value("featuredOnly").toBool());
		VoiceSettings all = v;
		all.featuredOnly = false;
		QVERIFY(all != v);

		const VoiceSettings odd = VoiceSettings::fromJson(
			QJsonObject{{"mode", "shout"}, {"rate", 500}, {"maxLength", 1}, {"soundCooldown", -5}});
		QCOMPARE(odd.mode, VoiceMode::Read);
		QCOMPARE(odd.ratePercent, 100);
		QCOMPARE(odd.maxLength, 20);
		QCOMPARE(odd.soundCooldownMs, 0);
	}

	void voicePerPlatform()
	{
		VoiceSettings v;
		v.mode = VoiceMode::Both;
		v.mutedPlatforms = {"kick"};
		v.platformModes = {{"tiktok", "sound"}, {"youtube", "read"}};
		v.platformWho = {{"tiktok", "mods"}};
		QCOMPARE(VoiceSettings::fromJson(v.toJson()), v);
		QCOMPARE(v.modeFor("tiktok"), VoiceMode::Sound);
		QCOMPARE(v.modeFor("twitch"), VoiceMode::Both);
		QCOMPARE(v.whoFor("tiktok"), tts::VoiceWho::Mods);
		QCOMPARE(v.whoFor("twitch"), tts::VoiceWho::All);
		QVERIFY(v.usesSound({"tiktok"}));
		QVERIFY(!v.usesSound({"youtube"}));
		QVERIFY(!v.usesSound({"kick", "youtube"})); // kick está apagada
		QVERIFY(!v.usesReading({"tiktok"}));

		// Valores raros se descartan; "all" no se guarda.
		const VoiceSettings odd = VoiceSettings::fromJson(QJsonObject{
			{"platformModes", QJsonObject{{"tiktok", "shout"}}}, {"platformWho", QJsonObject{{"tiktok", "all"}}}});
		QVERIFY(odd.platformModes.isEmpty());
		QVERIFY(odd.platformWho.isEmpty());

		const QJsonObject chat{{"kind", "chat"}, {"badges", QJsonArray{"subscriber"}}};
		const QJsonObject mod{{"kind", "chat"}, {"badges", QJsonArray{"moderator"}}};
		const QJsonObject owner{{"kind", "chat"}, {"badges", QJsonArray{"owner"}}};
		const QJsonObject gift{{"kind", "highlight"}, {"system", "Ana sent a Rose"}};
		using tts::VoiceWho;
		QVERIFY(tts::voiceWhoAllows(VoiceWho::All, chat));
		QVERIFY(!tts::voiceWhoAllows(VoiceWho::Mods, chat));
		QVERIFY(tts::voiceWhoAllows(VoiceWho::Mods, mod));
		QVERIFY(tts::voiceWhoAllows(VoiceWho::Mods, owner));
		QVERIFY(!tts::voiceWhoAllows(VoiceWho::Mods, gift));
		QVERIFY(tts::voiceWhoAllows(VoiceWho::Events, gift));
		QVERIFY(!tts::voiceWhoAllows(VoiceWho::Events, mod));
		QVERIFY(tts::voiceWhoAllows(VoiceWho::ModsEvents, mod));
		QVERIFY(tts::voiceWhoAllows(VoiceWho::ModsEvents, gift));
		QVERIFY(!tts::voiceWhoAllows(VoiceWho::ModsEvents, chat));
	}

	void voiceSourceVersionFromTypeId()
	{
		QCOMPARE(voiceSourceVersion("multichat_voice"), 0u);
		QCOMPARE(voiceSourceVersion("multichat_voice_v2"), 2u);
		QCOMPARE(voiceSourceVersion("multichat_voice_v3"), 3u);
	}

	// Nothing to migrate without old voice sources.
	void migrationNeedsASource() { QVERIFY(!migrateVoiceSources({}).has_value()); }

	// Untouched sources keep the default of their version: v2 read aloud, v0 did not.
	void migrationOfUntouchedSourcesFollowsTheirVersion()
	{
		const auto v2 = migrateVoiceSources({LegacyVoiceSource{2, {}}});
		QVERIFY(v2.has_value());
		QVERIFY(v2->settings.enabled);
		QCOMPARE(v2->settings, [] {
			VoiceSettings d;
			d.enabled = true;
			return d;
		}());
		const auto v0 = migrateVoiceSources({LegacyVoiceSource{0, {}}});
		QVERIFY(v0.has_value());
		QVERIFY(!v0->settings.enabled);
	}

	// The first source the user changed wins over untouched ones before it.
	void migrationTakesTheFirstChangedSource()
	{
		const QJsonObject changed{{"enabled", true},     {"mode", "sound"},     {"voice", "v1"},
					  {"rate", 80},         {"read_author", false}, {"read_tiktok", false},
					  {"max_length", 120},  {"sound_file", "/a.wav"}, {"sound_cooldown", 3000}};
		const auto m = migrateVoiceSources({LegacyVoiceSource{0, {}}, LegacyVoiceSource{0, changed},
						    LegacyVoiceSource{2, {{"rate", 10}}}});
		QVERIFY(m.has_value());
		const VoiceSettings &v = m->settings;
		QVERIFY(v.enabled);
		QCOMPARE(v.mode, VoiceMode::Sound);
		QCOMPARE(v.voice, QString("v1"));
		QCOMPARE(v.ratePercent, 80);
		QVERIFY(!v.readAuthor);
		QCOMPARE(v.mutedPlatforms, QStringList({"tiktok"}));
		QCOMPARE(v.maxLength, 120);
		QCOMPARE(v.soundFile, QString("/a.wav"));
		QCOMPARE(v.soundCooldownMs, 3000);
	}

	// Every source's blocked words move to the Filters list, without repeats.
	void migrationCollectsBlockedWordsOfEverySource()
	{
		const auto m = migrateVoiceSources({LegacyVoiceSource{2, {{"blocked_words", "tonto, feo\nTonto"}}},
						    LegacyVoiceSource{0, {{"blocked_words", "malo\nFEO"}}}});
		QVERIFY(m.has_value());
		QCOMPARE(m->blockedWords, QStringList({"tonto", "feo", "malo"}));
	}

	void mergeBlockedWordsSkipsRepeatsIgnoringCaseAndAccents()
	{
		QCOMPARE(mergeBlockedWords({"Canción", "spam"}, {"cancion", "SPAM", "nuevo", "nuevo"}),
			 QStringList({"Canción", "spam", "nuevo"}));
		QCOMPARE(mergeBlockedWords({}, {" a ", ""}), QStringList({"a"}));
	}

	void plainTextIsSpoken() { QCOMPARE(speechTextForMessage(message("hola a todos"), baseOptions()), QString("hola a todos")); }

	void authorPrefixIsOptional()
	{
		SpeechOptions o = baseOptions();
		QCOMPARE(speechTextForMessage(message("hola"), o), QString("hola"));
		o.includeAuthor = true;
		QCOMPARE(speechTextForMessage(message("hola"), o), QString("Ana dice: hola"));
	}

	// Un autor o un texto con "%2" o "%1" no se puede colar en el formato.
	void formatMarkersInUserTextAreLiteral()
	{
		SpeechOptions o = baseOptions();
		o.includeAuthor = true;
		QCOMPARE(speechTextForMessage(message("el 50%1 gana", "Eva%2"), o), QString("Eva%2 dice: el 50%1 gana"));
	}

	void emoteAndTextPartsAreJoined()
	{
		QJsonArray parts;
		parts.append(chat::textPart("hola"));
		parts.append(chat::emotePart("https://x/y.png", "Kappa"));
		parts.append(chat::textPart("mundo"));
		QCOMPARE(speechTextForMessage(chat::makeMessage("twitch", "c", "Ana", parts), baseOptions()), QString("hola mundo"));
	}

	void onlyEmotesIsNotSpoken()
	{
		QJsonArray parts;
		parts.append(chat::emotePart("https://x/y.png", "Kappa"));
		QVERIFY(speechTextForMessage(chat::makeMessage("twitch", "c", "Ana", parts), baseOptions()).isEmpty());
	}

	void linksAreRemoved()
	{
		QCOMPARE(cleanSpeechText("mira https://a.com/x?y=1 y HTTP://b.org ya www.c.net/z fin"), QString("mira y ya fin"));
		QCOMPARE(cleanSpeechText("awww.que lindo"), QString("awww.que lindo"));
		QVERIFY(speechTextForMessage(message("https://a.com"), baseOptions()).isEmpty());
	}

	void emojisAreRemovedButAccentsStay()
	{
		QCOMPARE(cleanSpeechText(QString::fromUtf8("hola😀mundo")), QString("hola mundo"));
		QCOMPARE(cleanSpeechText(QString::fromUtf8("🔥 ¡qué señal, niño! ❤️ ⭐")), QString::fromUtf8("¡qué señal, niño!"));
		QCOMPARE(cleanSpeechText(QString::fromUtf8("👨‍👩‍👧 familia 🇨🇴")), QString("familia"));
		QCOMPARE(cleanSpeechText(QString::fromUtf8("日本語 Привет")), QString::fromUtf8("日本語 Привет"));
		QVERIFY(speechTextForMessage(message(QString::fromUtf8("😀😀 🔥")), baseOptions()).isEmpty());
	}

	void whitespaceIsCollapsed() { QCOMPARE(cleanSpeechText("  a \n\t b   c  "), QString("a b c")); }

	void withoutLettersOrDigitsIsNotSpoken()
	{
		QVERIFY(speechTextForMessage(message("?!... ---"), baseOptions()).isEmpty());
		QVERIFY(speechTextForMessage(message("   "), baseOptions()).isEmpty());
		QCOMPARE(speechTextForMessage(message("7"), baseOptions()), QString("7"));
		// El autor por sí solo tampoco es motivo para hablar.
		SpeechOptions o = baseOptions();
		o.includeAuthor = true;
		QVERIFY(speechTextForMessage(message("!!!"), o).isEmpty());
	}

	void longTextIsCutAtAWordBoundary()
	{
		SpeechOptions o = baseOptions();
		o.maxLength = 10;
		QCOMPARE(speechTextForMessage(message("uno dos tres cuatro"), o), QString("uno dos"));
		QCOMPARE(speechTextForMessage(message("uno dos tr"), o), QString("uno dos tr"));
		// El espacio justo en el límite también es un corte limpio.
		QCOMPARE(speechTextForMessage(message("uno dos tr es"), o), QString("uno dos tr"));
		// Una sola palabra enorme se corta donde toque.
		QCOMPARE(speechTextForMessage(message("abcdefghijklmnop"), o), QString("abcdefghij"));
	}

	void cutNeverSplitsASurrogatePair()
	{
		SpeechOptions o = baseOptions();
		o.maxLength = 4;
		const QString cut = speechTextForMessage(message(QString::fromUtf8("abc𝒳𝒳𝒳")), o);
		QCOMPARE(cut, QString("abc"));
	}

	void authorDoesNotCountTowardsMaxLength()
	{
		SpeechOptions o = baseOptions();
		o.includeAuthor = true;
		o.maxLength = 4;
		QCOMPARE(speechTextForMessage(message("hola que tal"), o), QString("Ana dice: hola"));
	}

	void blockedWordsRejectTheWholeMessage()
	{
		SpeechOptions o = baseOptions();
		o.blockedWords = {"Tonto", "muy feo"};
		QVERIFY(speechTextForMessage(message("eres TONTO, de verdad"), o).isEmpty());
		QVERIFY(speechTextForMessage(message("es muy  feo eso"), o).isEmpty());
		// Palabra completa: que aparezca dentro de otra no cuenta.
		QCOMPARE(speechTextForMessage(message("tontos atontado"), o), QString("tontos atontado"));
		// Mayúsculas acentuadas y letras que no son ASCII como frontera de palabra.
		o.blockedWords = {"canción"};
		QVERIFY(speechTextForMessage(message("otra CANCIÓN"), o).isEmpty());
		o.blockedWords = {"can"};
		QCOMPARE(speechTextForMessage(message("cañcan"), o), QString::fromUtf8("cañcan"));
	}

	void blockedWordsApplyBeyondTheCutAndToAuthor()
	{
		SpeechOptions o = baseOptions();
		o.blockedWords = {"secreto"};
		o.maxLength = 5;
		QVERIFY(speechTextForMessage(message("hola que tal secreto"), o).isEmpty());
		o.maxLength = 0;
		// El nombre solo importa si se va a leer.
		QCOMPARE(speechTextForMessage(message("hola", "secreto"), o), QString("hola"));
		o.includeAuthor = true;
		QVERIFY(speechTextForMessage(message("hola", "secreto"), o).isEmpty());
	}

	// Bloquear una palabra del formato ("dice") no puede silenciar todos los mensajes.
	void blockedWordsIgnoreTheAuthorFormat()
	{
		SpeechOptions o = baseOptions();
		o.includeAuthor = true;
		o.blockedWords = {"dice"};
		QCOMPARE(speechTextForMessage(message("hola"), o), QString("Ana dice: hola"));
		// Sigue contando si lo escribe la persona, en el mensaje o en su nombre.
		QVERIFY(speechTextForMessage(message("ella dice hola"), o).isEmpty());
		QVERIFY(speechTextForMessage(message("hola", "dice"), o).isEmpty());
		// Una frase no se forma con el final del nombre y el texto del formato.
		o.blockedWords = {"Ana dice"};
		QCOMPARE(speechTextForMessage(message("hola"), o), QString("Ana dice: hola"));
	}

	void blockedWordsWithRegexCharactersAreLiteral()
	{
		SpeechOptions o = baseOptions();
		o.blockedWords = {"a.b", "c++"};
		QCOMPARE(speechTextForMessage(message("axb"), o), QString("axb"));
		QVERIFY(speechTextForMessage(message("uso c++ siempre"), o).isEmpty());
	}

	void parseBlockedWordsSplitsAndTrims()
	{
		QCOMPARE(parseBlockedWords(" uno, dos tres\n\ncuatro ,, "), QStringList({"uno", "dos tres", "cuatro"}));
		QVERIFY(parseBlockedWords("  ").isEmpty());
	}

	void platformFilter()
	{
		SpeechOptions o = baseOptions();
		o.allowedPlatforms = {"kick"};
		QVERIFY(speechTextForMessage(message("hola", "Ana", "twitch"), o).isEmpty());
		QCOMPARE(speechTextForMessage(message("hola", "Ana", "kick"), o), QString("hola"));
		o.allowedPlatforms.clear();
		QVERIFY(speechTextForMessage(message("hola", "Ana", "kick"), o).isEmpty());
	}

	void actionReadsAuthorAsSubject()
	{
		chat::MessageOptions action;
		action.action = true;
		SpeechOptions o = baseOptions();
		QCOMPARE(speechTextForMessage(message("saluda", "Ana", "twitch", action), o), QString("saluda"));
		o.includeAuthor = true;
		QCOMPARE(speechTextForMessage(message("saluda", "Ana", "twitch", action), o), QString("Ana saluda"));
	}

	void systemTextIsSpokenWithoutDoublingTheAuthor()
	{
		chat::MessageOptions sys;
		sys.kind = "highlight";
		sys.system = "Ana se suscribió por 6 meses";
		SpeechOptions o = baseOptions();
		o.includeAuthor = true;
		QCOMPARE(speechTextForMessage(message("", "Ana", "twitch", sys), o), QString("Ana se suscribió por 6 meses"));
		QCOMPARE(speechTextForMessage(message("gracias", "Ana", "twitch", sys), o),
			 QString("Ana dice: gracias")); // con comentario, el aviso no se lee

		sys.system = "Miembro hace 6 meses!";
		QCOMPARE(speechTextForMessage(message("gracias", "Ana", "youtube", sys), o),
			 QString("Ana dice: gracias"));
		QCOMPARE(speechTextForMessage(message("", "Ana", "youtube", sys), o), QString("Ana, Miembro hace 6 meses!"));
		o.includeAuthor = false;
		QCOMPARE(speechTextForMessage(message("", "Ana", "youtube", sys), o), QString("Miembro hace 6 meses!"));
	}

	void systemTextIsFilteredToo()
	{
		chat::MessageOptions sys;
		sys.system = "Ana envió secreto x3";
		SpeechOptions o = baseOptions();
		o.blockedWords = {"secreto"};
		QVERIFY(speechTextForMessage(message("", "Ana", "tiktok", sys), o).isEmpty());
	}

	void recoveredMessagesAreNotRead()
	{
		SpeechOptions o = baseOptions();
		chat::MessageOptions recovered;
		recovered.recovered = true;
		const QJsonObject missed = message("me perdí esto", "Ana", "starvios", recovered);
		QVERIFY(missed.value("recovered").toBool());
		QVERIFY(speechTextForMessage(missed, o).isEmpty());
		QVERIFY(!message("hola").contains("recovered"));
		QCOMPARE(speechTextForMessage(message("hola", "Ana", "starvios"), o), QString("hola"));
	}

	void starviosEmoteCodesAreNotRead()
	{
		SpeechOptions o = baseOptions();
		const auto spoken = [&](const QString &text, const QString &platform = QStringLiteral("starvios")) {
			return speechTextForMessage(message(text, "Ana", platform), o);
		};
		QCOMPARE(spoken("hola :mochi_sueno: amigos"), QString("hola amigos"));
		QCOMPARE(spoken(":abc::def: hola :Abc1:"), QString("hola"));
		QVERIFY(spoken(":abc: :def:").isEmpty());
		// El texto normal con dos puntos no cambia.
		QCOMPARE(spoken("son las 12:30:45 ya"), QString("son las 12:30:45 ya"));
		QCOMPARE(spoken("nota: esto: sigue"), QString("nota: esto: sigue"));
		QCOMPARE(spoken("clave:valor:otro"), QString("clave:valor:otro"));
		QCOMPARE(spoken("triste :( o :) feliz"), QString("triste :( o :) feliz"));
		QCOMPARE(spoken("uno :a: dos"), QString("uno :a: dos")); // demasiado corto para ser un código
		QCOMPARE(spoken("uno :esto_es_demasiado_largo_para_codigo: dos"),
			 QString("uno :esto_es_demasiado_largo_para_codigo: dos"));
		// En otras plataformas un :texto: no es un emote de Starvios.
		QCOMPARE(spoken("hola :abc: amigos", "twitch"), QString("hola :abc: amigos"));
	}

	void authorWithOnlyEmojisHasNoPrefix()
	{
		SpeechOptions o = baseOptions();
		o.includeAuthor = true;
		QCOMPARE(speechTextForMessage(message("hola", QString::fromUtf8("😀😀")), o), QString("hola"));
		QCOMPARE(speechTextForMessage(message("hola", QString::fromUtf8("Ana 😀")), o), QString("Ana dice: hola"));
	}

	void queueIsFifo()
	{
		BoundedQueue<int> q(3);
		QVERIFY(q.empty());
		QCOMPARE(q.push(1), std::size_t(0));
		QCOMPARE(q.push(2), std::size_t(0));
		int v = 0;
		QVERIFY(q.pop(v));
		QCOMPARE(v, 1);
		QVERIFY(q.pop(v));
		QCOMPARE(v, 2);
		QVERIFY(!q.pop(v));
	}

	void queueDropsTheOldestWhenFull()
	{
		BoundedQueue<int> q(2);
		q.push(1);
		q.push(2);
		QCOMPARE(q.push(3), std::size_t(1));
		QCOMPARE(q.push(4), std::size_t(1));
		QCOMPARE(q.droppedTotal(), std::size_t(2));
		QCOMPARE(q.size(), std::size_t(2));
		int v = 0;
		QVERIFY(q.pop(v));
		QCOMPARE(v, 3);
	}

	void queueRemovesMatchingItemsInOrder()
	{
		BoundedQueue<int> q(5);
		for (int i = 1; i <= 5; ++i)
			q.push(i);
		QCOMPARE(q.removeIf([](int v) { return v % 2 == 0; }), std::size_t(2));
		QCOMPARE(q.size(), std::size_t(3));
		QCOMPARE(q.removeIf([](int) { return false; }), std::size_t(0));
		QCOMPARE(q.droppedTotal(), std::size_t(0)); // removed on purpose, not for lack of space
		int v = 0;
		for (int expected : {1, 3, 5}) {
			QVERIFY(q.pop(v));
			QCOMPARE(v, expected);
		}
	}

	void deletedMessagesAreNotSpoken()
	{
		Rig rig(fastConfig());
		rig.engine->enqueue("actual", identity("twitch:a", "m1"));
		rig.engine->enqueue("borrado", identity("twitch:a", "m2"));
		rig.engine->enqueue("sigue", identity("twitch:a", "m3"));
		rig.engine->enqueue("sin id");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		QCOMPARE(rig.engine->cancel(scoped(chat::deleteMessage("twitch", "m2"), "twitch:a")), std::size_t(1));
		rig.speech->job(0).onDone();
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 2; }));
		QCOMPARE(rig.speech->job(1).request.text, QString("sigue"));

		// The one being spoken is cut too.
		rig.speech->job(1).onPcm(silence(5000));
		QVERIFY(waitFor([&] { return rig.frames() >= 20; }));
		QCOMPARE(rig.engine->cancel(scoped(chat::deleteMessage("twitch", "m3"), "twitch:a")), std::size_t(1));
		QVERIFY(waitFor([&] { return rig.speech->stops.load() == 1; }));
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 3; }));
		QCOMPARE(rig.speech->job(2).request.text, QString("sin id"));
		QCOMPARE(rig.engine->cancel(QJsonObject()), std::size_t(0));
	}

	// A deletion only cancels what it matches: same chat and platform, and a ban or timeout
	// (author) cancels every queued message of that user, whatever its id.
	void cancelFollowsTheDeletionScope()
	{
		Rig rig(fastConfig());
		rig.engine->enqueue("actual", identity("twitch:a", "m0"));
		rig.engine->enqueue("otro canal", identity("twitch:b", "m1", "u1", "ana"));
		rig.engine->enqueue("de ana", identity("twitch:a", "m2", "u1", "ana"));
		rig.engine->enqueue("de ana otra vez", identity("twitch:a", "m3", "u1", "ana"));
		rig.engine->enqueue("de bob", identity("twitch:a", "m4", "u2", "bob"));
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		// Same id in another chat: not touched.
		QCOMPARE(rig.engine->cancel(scoped(chat::deleteMessage("twitch", "m1"), "twitch:a")), std::size_t(0));
		QCOMPARE(rig.engine->cancel(scoped(chat::deleteAuthor("twitch", "u1", "ana"), "twitch:a")), std::size_t(2));
		rig.speech->job(0).onDone();
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 2; }));
		QCOMPARE(rig.speech->job(1).request.text, QString("otro canal"));
		rig.speech->job(1).onDone();
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 3; }));
		QCOMPARE(rig.speech->job(2).request.text, QString("de bob"));
	}

	// "Sound and voice": the sound and the text are one queue item, so a full queue drops both
	// together and a deletion cancels both; the sound plays first, then the voice.
	void soundAndTextShareOneQueueItem()
	{
		VoiceEngineConfig config = fastConfig();
		config.queueLimit = 2;
		Rig rig(config);
		const auto sound = sharedSilence(60);
		rig.engine->enqueue("actual", identity("twitch:a", "m0"));
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		QCOMPARE(rig.engine->enqueue("a", identity("twitch:a", "m1"), sound), std::size_t(0));
		QCOMPARE(rig.engine->enqueue("b", identity("twitch:a", "m2"), sound), std::size_t(0));
		QCOMPARE(rig.engine->enqueue("c", identity("twitch:a", "m3"), sound), std::size_t(1)); // "a" and its sound
		QCOMPARE(rig.engine->cancel(scoped(chat::deleteMessage("twitch", "m3"), "twitch:a")), std::size_t(1));
		QCOMPARE(sound.use_count(), long(2)); // queued by reference, not copied

		rig.speech->job(0).onDone();
		QVERIFY(waitFor([&] { return rig.frames() == 60; })); // b's sound...
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 2; }));
		QCOMPARE(rig.speech->job(1).request.text, QString("b")); // ...then b's text
		rig.speech->job(1).onPcm(silence(40));
		rig.speech->job(1).onDone();
		QVERIFY(waitFor([&] { return rig.frames() == 100; }));
		QThread::msleep(40);
		QCOMPARE(rig.speech->jobCount(), 2); // nothing of "a" nor "c"
	}

	void queueCapacityChangesAndClear()
	{
		BoundedQueue<int> q(4);
		for (int i = 0; i < 4; ++i)
			q.push(i);
		QCOMPARE(q.setCapacity(1), std::size_t(3));
		int v = 0;
		QVERIFY(q.pop(v));
		QCOMPARE(v, 3);
		q.setCapacity(0); // un límite inválido se queda en uno
		QCOMPARE(q.capacity(), std::size_t(1));
		q.push(1);
		q.clear();
		QVERIFY(q.empty());
	}

	void pcmKeepsFloatAndScalesIntegers()
	{
		const float f[] = {0.5f, -0.5f};
		const float *fp[] = {f};
		PcmBuffer a = toFloatPcm(fp, 1, 2, 1, false, 22050);
		QCOMPARE(a.sampleRate, uint32_t(22050));
		QCOMPARE(a.frames(), std::size_t(2));
		QCOMPARE(a.samples[1], -0.5f);

		const int16_t i[] = {16384, -32768};
		const int16_t *ip[] = {i};
		PcmBuffer b = toFloatPcm(ip, 1, 2, 1, false, 48000);
		QCOMPARE(b.samples[0], 0.5f);
		QCOMPARE(b.samples[1], -1.0f);

		const int32_t l[] = {1073741824};
		const int32_t *lp[] = {l};
		QCOMPARE(toFloatPcm(lp, 1, 1, 1, false, 48000).samples[0], 0.5f);

		const double d[] = {0.25};
		const double *dp[] = {d};
		QCOMPARE(toFloatPcm(dp, 1, 1, 1, false, 48000).samples[0], 0.25f);
	}

	void pcmInterleavesPlanarStereo()
	{
		const float l[] = {1.0f, 2.0f};
		const float r[] = {3.0f, 4.0f};
		const float *planar[] = {l, r};
		PcmBuffer a = toFloatPcm(planar, 2, 2, 2, false, 22050);
		QCOMPARE(a.channels, uint32_t(2));
		QCOMPARE(a.samples, (std::vector<float>{1.0f, 3.0f, 2.0f, 4.0f}));

		const float mixed[] = {1.0f, 3.0f, 2.0f, 4.0f};
		const float *inter[] = {mixed};
		QCOMPARE(toFloatPcm(inter, 1, 2, 2, true, 22050).samples, a.samples);
	}

	void pcmDownmixesMoreThanTwoChannels()
	{
		const int16_t all[] = {16384, 16384, 16384, 0, 0, 0};
		const int16_t *inter[] = {all};
		PcmBuffer a = toFloatPcm(inter, 1, 2, 3, true, 44100);
		QCOMPARE(a.channels, uint32_t(1));
		QCOMPARE(a.samples, (std::vector<float>{0.5f, 0.0f}));
	}

	void pcmRejectsInvalidBuffers()
	{
		const float f[] = {0.5f};
		const float *fp[] = {f};
		const float *none[] = {nullptr};
		QVERIFY(toFloatPcm(fp, 1, 0, 1, false, 22050).samples.empty());
		QVERIFY(toFloatPcm(fp, 1, 1, 0, false, 22050).samples.empty());
		QVERIFY(toFloatPcm(fp, 1, 1, 1, false, 0).samples.empty());
		QVERIFY(toFloatPcm(fp, 1, 1, 2, false, 22050).samples.empty()); // falta un plano
		QVERIFY(toFloatPcm(none, 1, 1, 1, false, 22050).samples.empty());
	}

	// Sin textos no hay sintetizador: la fuente activada pero sin chat no gasta nada.
	// ---- Notification sound (T7b) ----

	void chimeIsShortQuietAndFadedAtBothEnds()
	{
		const PcmBuffer chime = notificationChime(48000);
		QCOMPARE(chime.sampleRate, uint32_t(48000));
		QCOMPARE(chime.channels, uint32_t(1));
		QVERIFY(chime.frames() >= 48000 / 5 && chime.frames() <= 48000 * 3 / 10); // 200–300 ms
		const float peak = peakOf(chime);
		QVERIFY(peak <= 0.26f); // -12 dBFS = 0.251
		QVERIFY(peak >= 0.20f); // it is audible, not a whisper
		for (std::size_t i = 0; i < 48; ++i) // first millisecond: attack from silence
			QVERIFY(std::abs(chime.samples[i]) < 0.05f);
		for (std::size_t i = chime.samples.size() - 240; i < chime.samples.size(); ++i) // last 5 ms
			QVERIFY(std::abs(chime.samples[i]) < 0.02f);
		// Another sample rate gives the same duration.
		const PcmBuffer other = notificationChime(22050);
		QVERIFY(std::abs(double(other.frames()) / 22050 - double(chime.frames()) / 48000) < 0.002);
		QVERIFY(notificationChime(0).samples.empty());
	}

	void wavParserReadsPcm16MonoAndStereo()
	{
		const PcmBuffer mono = parseWav(wavFile({0, 16384, -16384, 32767}, 1, 8000));
		QCOMPARE(mono.sampleRate, uint32_t(8000));
		QCOMPARE(mono.channels, uint32_t(1));
		QCOMPARE(mono.frames(), std::size_t(4));
		QCOMPARE(mono.samples[1], 0.5f);
		QCOMPARE(mono.samples[2], -0.5f);

		const PcmBuffer stereo = parseWav(wavFile({100, -100, 200, -200}, 2, 44100, 16, true));
		QCOMPARE(stereo.channels, uint32_t(2));
		QCOMPARE(stereo.frames(), std::size_t(2));
		QCOMPARE(stereo.sampleRate, uint32_t(44100));
		QVERIFY(stereo.samples[3] < 0);
	}

	void wavParserRejectsWhatItDoesNotUnderstand()
	{
		QVERIFY(parseWav(QByteArray()).samples.empty());
		QVERIFY(parseWav(QByteArray("RIFF....WAVEjunk")).samples.empty());
		QVERIFY(parseWav(wavFile({1, 2}, 1, 8000, 8)).samples.empty());   // 8-bit
		QVERIFY(parseWav(wavFile({1, 2}, 1, 8000, 24)).samples.empty());  // 24-bit
		QVERIFY(parseWav(wavFile({1, 2}, 3, 8000)).samples.empty());      // 3 channels
		QVERIFY(parseWav(wavFile({1, 2}, 1, 8000, 16, false, 4000)).samples.empty()); // data chunk longer than the file
		QByteArray truncated = wavFile({1, 2, 3, 4}, 1, 8000);
		truncated.chop(3);
		QVERIFY(parseWav(truncated).samples.empty());
		// Longer than allowed: 11 s at 1000 Hz with a 10 s limit.
		QVERIFY(parseWav(wavFile(std::vector<int16_t>(11000, 1), 1, 1000), 10.0).samples.empty());
		QCOMPARE(parseWav(wavFile(std::vector<int16_t>(9000, 1), 1, 1000), 10.0).frames(), std::size_t(9000));
	}

	void resampleInterpolatesLinearly()
	{
		PcmBuffer in;
		in.sampleRate = 1000;
		in.channels = 1;
		in.samples = {0.0f, 1.0f, 0.0f};
		const PcmBuffer up = resamplePcm(in, 2000);
		QCOMPARE(up.sampleRate, uint32_t(2000));
		QCOMPARE(up.frames(), std::size_t(6));
		QCOMPARE(up.samples[0], 0.0f);
		QCOMPARE(up.samples[1], 0.5f);
		QCOMPARE(up.samples[2], 1.0f);
		QCOMPARE(up.samples[3], 0.5f);
		const PcmBuffer same = resamplePcm(in, 1000);
		QCOMPARE(same.samples, in.samples);
		PcmBuffer stereo;
		stereo.sampleRate = 1000;
		stereo.channels = 2;
		stereo.samples = {1.0f, -1.0f, 0.0f, 0.0f};
		const PcmBuffer down = resamplePcm(stereo, 500);
		QCOMPARE(down.channels, uint32_t(2));
		QCOMPARE(down.frames(), std::size_t(1));
		QCOMPARE(down.samples[0], 1.0f);
		QCOMPARE(down.samples[1], -1.0f);
		QVERIFY(resamplePcm(in, 0).samples.empty());
	}

	void chimeCooldownAllowsOnePerWindow()
	{
		const uint64_t ms = 1000000ULL;
		QVERIFY(chimeAllowed(5000 * ms, 0, 1500));          // never played yet
		QVERIFY(!chimeAllowed(5000 * ms, 4000 * ms, 1500)); // 1 s ago
		QVERIFY(chimeAllowed(5500 * ms, 4000 * ms, 1500));  // exactly the window
		QVERIFY(chimeAllowed(9000 * ms, 4000 * ms, 1500));
		QVERIFY(chimeAllowed(4001 * ms, 4000 * ms, 0)); // no cooldown
		QVERIFY(!chimeAllowed(3000 * ms, 4000 * ms, 1500)); // clock went backwards: wait
	}

	// A sound goes through the same queue as the texts: real-time pace, no synthesizer, and
	// cancel() drops it when its message is deleted.
	void soundsPlayWithoutTheSynthesizerAndCanBeCancelled()
	{
		Rig rig(fastConfig());
		rig.engine->enqueueSound(sharedSilence(60), identity("twitch:a", "m1"));
		QVERIFY(waitFor([&] { return rig.frames() == 60; }));
		QCOMPARE(rig.speech->created.load(), 0);

		rig.engine->enqueue("texto", identity("twitch:a", "m2"));
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		rig.engine->enqueueSound(sharedSilence(60), identity("twitch:a", "m3"));
		rig.engine->enqueueSound(sharedSilence(60), identity("twitch:a", "m4"));
		QCOMPARE(rig.engine->cancel(scoped(chat::deleteMessage("twitch", "m3"), "twitch:a")), std::size_t(1));
		rig.speech->job(0).onDone();
		QVERIFY(waitFor([&] { return rig.frames() == 120; }));
		QThread::msleep(40);
		QCOMPARE(rig.frames(), uint64_t(120)); // m3 never played
		QVERIFY(rig.engine->enqueueSound(std::make_shared<const PcmBuffer>(), identity("twitch:a", "e")) == 0);
		QVERIFY(rig.engine->enqueueSound(nullptr) == 0);
	}

	void backendIsCreatedOnFirstText()
	{
		Rig rig(fastConfig());
		QThread::msleep(20);
		QCOMPARE(rig.speech->created.load(), 0);
		rig.speech->autoRenderMs = 20;
		rig.engine->enqueue("hola");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		QCOMPARE(rig.speech->created.load(), 1);
	}

	// El audio llega de golpe y debe salir a ritmo real, en trozos pequeños y en orden.
	void audioIsDeliveredAtRealTimePace()
	{
		Rig rig(fastConfig());
		rig.speech->autoRenderMs = 300;
		rig.engine->enqueue("hola");
		QVERIFY(waitFor([&] { return rig.frames() == 300; }));

		const auto chunks = rig.snapshot();
		QVERIFY(chunks.size() >= 10);
		for (std::size_t i = 0; i < chunks.size(); ++i) {
			QVERIFY(chunks[i].frames <= 20); // 20 ms a 1000 Hz
			QCOMPARE(chunks[i].rate, uint32_t(1000));
			if (i > 0) {
				QVERIFY(chunks[i].timestampNs > chunks[i - 1].timestampNs);
				const uint64_t expected = uint64_t(chunks[i - 1].frames) * 1000000u;
				QVERIFY(chunks[i].timestampNs - chunks[i - 1].timestampNs >= expected);
			}
		}
		// Del primer al último trozo pasan al menos los 280 ms de audio que hay entre ellos,
		// con un margen por el redondeo del temporizador.
		QVERIFY(chunks.back().wallMs - chunks.front().wallMs >= 260);
	}

	void textsAreSpokenOneAfterAnother()
	{
		Rig rig(fastConfig());
		rig.engine->enqueue("uno");
		rig.engine->enqueue("dos");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		QCOMPARE(rig.speech->job(0).request.text, QString("uno"));

		// Sin terminar de generar, el segundo espera; aunque el audio se haya entregado.
		rig.speech->job(0).onPcm(silence(40));
		QVERIFY(waitFor([&] { return rig.frames() == 40; }));
		QThread::msleep(30);
		QCOMPARE(rig.speech->jobCount(), 1);

		rig.speech->job(0).onDone();
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 2; }));
		QCOMPARE(rig.speech->job(1).request.text, QString("dos"));
	}

	// Un búfer con otro formato a mitad de un texto se entrega con su propio formato.
	void formatChangesAreRespected()
	{
		Rig rig(fastConfig());
		rig.engine->enqueue("uno");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		rig.speech->job(0).onPcm(silence(20, 1, 1000));
		rig.speech->job(0).onPcm(silence(20, 2, 2000));
		QVERIFY(waitFor([&] { return rig.frames() == 60; }));
		const auto chunks = rig.snapshot();
		QCOMPARE(chunks.front().rate, uint32_t(1000));
		QCOMPARE(chunks.back().rate, uint32_t(2000));
	}

	void voiceAndRateApplyToTheNextText()
	{
		Rig rig(fastConfig());
		rig.engine->setVoice("voz-a", 0.75);
		rig.engine->enqueue("uno");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		QCOMPARE(rig.speech->job(0).request.voiceId, QString("voz-a"));
		QCOMPARE(rig.speech->job(0).request.rate, 0.75);
	}

	void skipDrainsTheCurrentAudioAndContinues()
	{
		Rig rig(fastConfig());
		rig.engine->enqueue("largo");
		rig.engine->enqueue("siguiente");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		const auto first = rig.speech->job(0);
		first.onPcm(silence(5000));
		QVERIFY(waitFor([&] { return rig.frames() >= 40; }));

		rig.engine->skipCurrent();
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 2; }));
		QCOMPARE(rig.speech->stops.load(), 1);
		QCOMPARE(rig.speech->job(1).request.text, QString("siguiente"));
		const uint64_t after = rig.frames();
		QVERIFY(after < 1000);

		// Lo que llegue tarde del texto cortado se ignora y no da por terminado al nuevo.
		first.onPcm(silence(1000));
		first.onDone();
		QThread::msleep(40);
		QCOMPARE(rig.frames(), after);
		rig.speech->job(1).onPcm(silence(40));
		QVERIFY(waitFor([&] { return rig.frames() == after + 40; }));
	}

	// Saltar pasa al siguiente texto sin pausa. Si su primer trozo saliera con una marca de tiempo
	// en el pasado, OBS podría aumentar su búfer de audio global para siempre.
	void firstChunkOfATextStartsAtTheCurrentTime()
	{
		VoiceEngineConfig config = fastConfig();
		config.resyncMs = 60000; // aquí no debe ayudar el reajuste por retraso dentro de un texto
		Rig rig(config);
		rig.engine->enqueue("largo");
		rig.engine->enqueue("siguiente");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		rig.speech->job(0).onPcm(silence(5000));
		QVERIFY(waitFor([&] { return rig.frames() >= 40; }));

		rig.engine->skipCurrent();
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 2; }));
		const uint64_t skippedFrames = rig.frames();
		QThread::msleep(80); // lo que tarda el sintetizador en dar el primer audio

		const std::size_t skippedChunks = rig.snapshot().size();
		const uint64_t beforeAudio = steadyNs();
		rig.speech->job(1).onPcm(silence(100));
		QVERIFY(waitFor([&] { return rig.frames() == skippedFrames + 100; }));

		const auto chunks = rig.snapshot();
		QVERIFY(chunks.at(skippedChunks).timestampNs >= beforeAudio);
	}

	// Si el motor aún lleva ventaja sobre el reloj, el texto nuevo no puede pisar lo ya entregado.
	void newTextNeverOverlapsWhatWasDelivered()
	{
		Rig rig(fastConfig());
		rig.engine->enqueue("largo");
		rig.engine->enqueue("siguiente");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		rig.speech->job(0).onPcm(silence(5000));
		QVERIFY(waitFor([&] { return rig.frames() >= 40; }));

		rig.engine->skipCurrent();
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 2; }));
		const uint64_t skippedFrames = rig.frames();
		rig.speech->job(1).onPcm(silence(40));
		QVERIFY(waitFor([&] { return rig.frames() == skippedFrames + 40; }));

		const auto chunks = rig.snapshot();
		for (std::size_t i = 1; i < chunks.size(); ++i) {
			const uint64_t duration = uint64_t(chunks[i - 1].frames) * 1000000000ULL / chunks[i - 1].rate;
			QVERIFY(chunks[i].timestampNs >= chunks[i - 1].timestampNs + duration);
		}
	}

	// Dentro de un texto, una pausa pequeña no abre un hueco: el audio sigue siendo continuo.
	void timelineStaysContinuousWithinAText()
	{
		VoiceEngineConfig config = fastConfig();
		config.resyncMs = 60000;
		Rig rig(config);
		rig.engine->enqueue("uno");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		rig.speech->job(0).onPcm(silence(20));
		QVERIFY(waitFor([&] { return rig.frames() == 20; }));
		QThread::msleep(60);
		rig.speech->job(0).onPcm(silence(20));
		QVERIFY(waitFor([&] { return rig.frames() == 40; }));

		const auto chunks = rig.snapshot();
		QCOMPARE(chunks.size(), std::size_t(2));
		QCOMPARE(chunks[1].timestampNs - chunks[0].timestampNs, uint64_t(20000000));
	}

	void skipWithNothingPlayingIsHarmless()
	{
		Rig rig(fastConfig());
		rig.engine->skipCurrent();
		rig.engine->clear();
		QThread::msleep(10);
		QCOMPARE(rig.speech->created.load(), 0);
		rig.engine->enqueue("hola");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
	}

	void clearEmptiesTheQueueAndStopsSpeech()
	{
		Rig rig(fastConfig());
		rig.engine->enqueue("uno");
		rig.engine->enqueue("dos");
		rig.engine->enqueue("tres");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		rig.speech->job(0).onPcm(silence(5000));
		QVERIFY(waitFor([&] { return rig.frames() >= 20; }));
		rig.engine->clear();
		QVERIFY(waitFor([&] { return rig.speech->stops.load() == 1; }));
		QThread::msleep(60);
		QCOMPARE(rig.speech->jobCount(), 1);
		const uint64_t frames = rig.frames();
		QThread::msleep(40);
		QCOMPARE(rig.frames(), frames);
	}

	void fullQueueDropsTheOldestText()
	{
		VoiceEngineConfig config = fastConfig();
		config.queueLimit = 2;
		Rig rig(config);
		rig.engine->enqueue("actual");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		QCOMPARE(rig.engine->enqueue("a"), std::size_t(0));
		QCOMPARE(rig.engine->enqueue("b"), std::size_t(0));
		QCOMPARE(rig.engine->enqueue("c"), std::size_t(1));
		QCOMPARE(rig.engine->droppedTotal(), std::size_t(1));
		rig.speech->job(0).onDone();
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 2; }));
		QCOMPARE(rig.speech->job(1).request.text, QString("b"));
	}

	// Si el sintetizador se queda callado no debe bloquear la lectura para siempre.
	void stalledBackendIsAbandoned()
	{
		VoiceEngineConfig config = fastConfig();
		config.stallMs = 50;
		Rig rig(config);
		rig.engine->enqueue("mudo");
		rig.engine->enqueue("siguiente");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 2; }));
		QCOMPARE(rig.speech->job(1).request.text, QString("siguiente"));
		QVERIFY(rig.stalls.load() >= 1);
		QVERIFY(rig.speech->stops.load() >= 1);
	}

	// Destruir la fuente en plena lectura: se detiene el sintetizador, no sale más audio y las
	// funciones que el sintetizador aún tenga guardadas se pueden llamar sin peligro.
	void destroyingWhilePlayingIsSafe()
	{
		Rig rig(fastConfig());
		rig.engine->enqueue("largo");
		rig.engine->enqueue("otro");
		QVERIFY(waitFor([&] { return rig.speech->jobCount() == 1; }));
		const auto job = rig.speech->job(0);
		job.onPcm(silence(5000));
		QVERIFY(waitFor([&] { return rig.frames() >= 20; }));

		QElapsedTimer timer;
		timer.start();
		rig.engine.reset();
		QVERIFY(timer.elapsed() < 1000); // no espera a que termine de hablar
		QCOMPARE(rig.speech->stops.load(), 1);

		const uint64_t frames = rig.frames();
		job.onPcm(silence(100));
		job.onDone();
		QThread::msleep(40);
		QCOMPARE(rig.frames(), frames);
		QCOMPARE(rig.speech->jobCount(), 1);
	}

	void destroyingAnIdleEngineCreatesNoBackend()
	{
		Rig rig(fastConfig());
		rig.engine.reset();
		QCOMPARE(rig.speech->created.load(), 0);
		QCOMPARE(rig.speech->stops.load(), 0);
	}
};

QTEST_GUILESS_MAIN(TtsTest)
#include "test-tts.moc"
