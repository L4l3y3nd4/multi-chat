#pragma once

// Gestiona los chats configurados: detecta qué plataformas están en vivo (multistream),
// conecta y desconecta los chats y reparte los mensajes al dock y al overlay.
// Vive en el hilo principal de Qt; los conectores y las consultas corren en hilos aparte.

#include "chat/message.hpp"
#include "chat/platforms.hpp"
#include "chat-history.hpp"
#include "config-store.hpp"
#include "featured-state.hpp"
#include "tts/voice-settings.hpp"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>

#include <functional>
#include <memory>
#include <vector>

class ChatManager : public QObject {
	Q_OBJECT

public:
	enum class Mode { Auto, Always };

	struct Source {
		chat::SourceInfo info;
		int live = -1;           // 1 en vivo, 0 offline, -1 no se sabe
		int viewers = -1;        // espectadores ahora mismo, -1 si no se sabe
		QString status = "idle"; // idle | connecting | waiting | connected | error
		QString detail;
		std::shared_ptr<chat::Connector> connector;
		quint64 generation = 0; // descarta avisos de conectores ya parados
		qint64 nextCheck = 0;
		bool checking = false;
		qint64 lastLiveOk = 0;    // última consulta que dijo «en vivo»
		qint64 liveViewersAt = 0; // último recuento en tiempo real del conector (TikTok)
	};

	// Everything the manager needs from outside: OBS in the plugin (see plugin-main.cpp), fakes in
	// tests. Empty hooks fall back to the defaults noted on each one.
	struct Environment {
		ConfigStore store;          // config.json; an empty path loads nothing and cannot save
		chat::Translator translate; // locale lookup (returns the key when missing); empty = English
		// One log line; warning = true for problems. Empty = no logging.
		std::function<void(bool warning, const QString &line)> log;
		// Empty = chat::createConnector.
		std::function<std::shared_ptr<chat::Connector>(const chat::SourceInfo &, chat::Connector::PostFn,
								 chat::Connector::ReportFn)>
			createConnector;
		// Runs on a worker thread. Empty = chat::checkLive.
		std::function<chat::LiveResult(const chat::SourceInfo &)> checkLive;
		// Milliseconds since the epoch. Empty = the system clock.
		std::function<qint64()> clock;
	};

	explicit ChatManager(Environment environment);

	// The plugin's manager. install() builds it with the given environment the first time; instance()
	// builds it with an empty one if nothing was installed yet.
	static void install(Environment environment);
	static ChatManager &instance();

	void load();
	void save() const;
	void shutdown();

	// Configured chats in the user's order, paused ones included.
	QList<chat::ChatEntry> chats() const { return chats_; }
	Mode mode() const { return mode_; }
	// The first-run assistant was shown (or skipped); saved in config.json as "wizardShown".
	bool wizardShown() const { return config_.value("wizardShown").toBool(); }
	void setWizardShown();
	// Test messages: the test chat in the dock and the sample messages of the on-screen sources.
	// One switch for everything, saved in config.json as "testMessages".
	bool testMessages() const { return demo_; }
	// 7TV, BetterTTV and FrankerFaceZ emotes, saved in config.json as "thirdPartyEmotes" (on by
	// default). Changing it reconnects the chats that use them.
	// Shows (and reads, if the voice is on) a made-up donation, subscription, gift or raid, a
	// different one each time, to try the overlays and the voice. Works without test messages on.
	void sendTestSupport();
	bool thirdPartyEmotes() const { return config_.value("thirdPartyEmotes").toBool(true); }
	void setThirdPartyEmotes(bool on);
	void setTestMessages(bool on);
	// Optional Twitch OAuth token (followers and channel points through EventSub), saved in
	// config.json as "twitchToken". Changing it reconnects the Twitch chats.
	QString twitchToken() const { return config_.value("twitchToken").toString(); }
	void setTwitchToken(const QString &token) { setTwitchSetting("twitchToken", token); }
	// Twitch keys in config.json: twitchToken, twitchRefreshToken, twitchClientId, twitchClientSecret.
	// Changing one reconnects the Twitch chats.
	QString twitchSetting(const QString &key) const { return config_.value(key).toString(); }
	void setTwitchSetting(const QString &key, const QString &value);
	// Twitch chats in the list (channel names), and whether a token is set to write or moderate.
	QStringList twitchChannels() const;
	bool twitchCanAct() const;
	// Runs what was typed in the dock's chat box (text or /ban, /timeout, /unban) in `channel`, or a
	// moderation action from a message's menu, in the background; twitchActionDone tells the result.
	void twitchAction(const QString &channel, const QString &input);
	void twitchModerate(const QJsonObject &message, const QString &action, int seconds = 0);
	// Scenes from older versions had a per-source "preview": the first one turned on by hand
	// turns the switch on, once (see chat::adoptLegacyPreview). Callable from any thread.
	void adoptLegacyPreview(bool legacyPreview);
	// Changes the chat list: paused chats are disconnected but kept, and sources follow the list's
	// order. Returns the (translated) errors of the invalid entries.
	QStringList configure(const QList<chat::ChatEntry> &chats, Mode mode);

	// Voice (read the chat aloud), saved in config.json as "voice". setVoiceSettings saves and
	// emits voiceSettingsChanged when something changed.
	tts::VoiceSettings voiceSettings() const { return voice_; }
	void setVoiceSettings(const tts::VoiceSettings &settings);
	// Voice sources saved in scenes by older versions: while config.json has no "voice", the
	// first call with sources takes their settings (see tts::migrateVoiceSources) and appends
	// their blocked words to the Filters. Later calls change nothing.
	void migrateLegacyVoice(const QList<tts::LegacyVoiceSource> &sources);
	// Volume, mute, monitoring and filters of the plugin's voice output, as obs_save_source gives
	// them, saved in config.json as "voiceOutput" (empty = none saved yet).
	QJsonObject voiceOutputState() const { return config_.value("voiceOutput").toObject(); }
	void setVoiceOutputState(const QJsonObject &state);

	// Hidden users, commands and blocked words. They apply to messages that arrive from now on.
	chat::FilterRules filters() const { return filters_; }
	void setFilters(const chat::FilterRules &rules) { filters_ = rules; }

	void setStreaming(bool active, const QString &service = {});
	void refresh();
	// Empties the history; undoClear() brings it back until discardUndo() or the next clear.
	void clear();
	bool undoClear();
	void discardUndo();

	// Local moderation from the dock: same path as a platform deletion (dock, overlay and
	// featured drop the message), without touching the platform.
	void hideMessage(const QJsonObject &message);
	// Adds the author to the hidden users filter (saved) and removes their messages from that chat.
	void hideUser(const QJsonObject &message);

	QJsonObject state() const;
	QJsonArray history() const;
	// The current poll, pinned message and chat modes of each connected chat (see chat::isChatEvent),
	// each with its "source".
	QJsonArray chatEvents() const;

	// Mensaje destacado (el que la fuente "Multichat (destacado)" muestra en grande).
	// Vacío si no hay ninguno. featuredAt: cuándo se destacó, en ms desde la época.
	QJsonObject featured() const { return featured_.current(); }
	qint64 featuredAt() const { return featured_.changedAt(); }
	// Destaca el mensaje del historial con ese id. Devuelve false si ya no está.
	bool feature(const QString &id);
	void feature(const QJsonObject &message);
	void clearFeatured();
	// Vuelve a destacar el último mensaje destacado (aunque ya se haya quitado).
	void reshowLast();
	// Pausa: el destacado se queda en pantalla hasta que se quite (ver FeaturedState::setPaused).
	bool featuredPaused() const { return featured_.paused(); }
	void setFeaturedPaused(bool paused);
	// Auto-hide: each featured source reports its policy (on create/update) and withdraws it
	// when destroyed; the manager hides the message after the shortest enabled duration, so the
	// dock, the hotkeys and every page stay in sync. Callable from any thread.
	void setFeaturedAutoHide(const QString &sourceId, const chat::FeaturedHidePolicy &policy);
	void removeFeaturedAutoHide(const QString &sourceId);

signals:
	void message(const QJsonObject &message);
	void stateChanged(const QJsonObject &state);
	void cleared();
	// undoClear() put the cleared messages back into history().
	void restored();
	// filters() changed outside the settings dialog: `hiddenUser` was hidden from the dock.
	void filtersChanged(const QString &hiddenUser);
	// testMessages() changed (from the dock, the settings or the assistant).
	void testMessagesChanged(bool on);
	// Moderation: messages deleted by the platform (see chat::deleteMessage). `ids` lists the
	// history messages removed; consumers holding more messages use chat::deletionMatches.
	void deleted(const QJsonObject &deletion);
	// voiceSettings() changed (settings dialog, assistant or migration).
	void voiceSettingsChanged();
	// The Twitch token was renewed on its own (the settings dialog shows the new one).
	void twitchTokensChanged();
	// Result of twitchAction/twitchModerate: `text` empty when there is nothing to say.
	void twitchActionDone(bool ok, const QString &text);
	// Cambió el destacado; vacío = se quitó.
	void featuredChanged(const QJsonObject &message);
	void featuredPausedChanged(bool paused);
	// A poll, pinned message or chat mode changed (with "remove": true, it ended).
	void chatEvent(const QJsonObject &event);

private:
	qint64 now() const;
	QString text(const QString &key) const;
	void log(bool warning, const QString &line) const;
	void storeTwitchTokens(const QString &token, const QString &refresh);
	void runTwitchAction(const QString &channel, const QVariant &command, const QString &userId,
			     const QString &messageId);
	void tick();
	bool wants(const Source &s) const;
	void connectSource(Source &s);
	void disconnectSource(Source &s);
	void reapRetired(bool wait);
	void publishState();
	void receive(QJsonObject object);
	void applyDeletion(QJsonObject deletion);
	void applyChatEvent(QJsonObject event);
	void dropChatEvents(const QString &source);
	void armFeaturedTimer();
	Source *find(const QString &key, quint64 generation);

	Environment env_;
	QList<chat::ChatEntry> chats_;
	QJsonObject config_; // as loaded: keys this version does not know are written back untouched
	QStringList errors_;
	Mode mode_ = Mode::Auto;
	bool demo_ = false; // testMessages(): the "demo:demo" chat is connected
	bool streaming_ = false;
	QString service_;
	qint64 boostUntil_ = 0;
	quint64 nextGeneration_ = 1;
	std::vector<std::unique_ptr<Source>> sources_;
	std::vector<std::shared_ptr<chat::Connector>> retired_;
	ChatHistory history_;
	int testSupportIndex_ = 0;
	QHash<QString, QJsonObject> events_; // "<source>|<type>" → the latest chat event
	chat::FilterRules filters_ = chat::FilterRules::defaults();
	tts::VoiceSettings voice_;
	FeaturedState featured_;
	QTimer featuredTimer_;
	QJsonObject lastState_;
	QTimer timer_;
	QThreadPool pool_;
	bool shutdown_ = false;
};
