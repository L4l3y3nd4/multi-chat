#include "chat-manager.hpp"
#include "chat/emotes.hpp"
#include "platforms-registry.hpp"
#include "chat/platforms.hpp"

#include <QDateTime>
#include <QPointer>

#include <algorithm>
#include <climits>

namespace {

// Servicios de OBS que ya indican multistream (transmiten a varias plataformas a la vez).
const char *const kMultiServices[] = {"restream", "castr", "streamyard", "multistream", "prism"};

ChatManager *gInstance = nullptr; // vive hasta que OBS cierra

} // namespace

void ChatManager::install(Environment environment)
{
	if (!gInstance)
		gInstance = new ChatManager(std::move(environment));
}

ChatManager &ChatManager::instance()
{
	if (!gInstance)
		gInstance = new ChatManager(Environment{});
	return *gInstance;
}

ChatManager::ChatManager(Environment environment) : env_(std::move(environment))
{
	if (!env_.createConnector)
		env_.createConnector = [](const chat::SourceInfo &source, chat::Connector::PostFn post,
					  chat::Connector::ReportFn report) {
			return chat::createConnector(source, std::move(post), std::move(report));
		};
	if (!env_.checkLive)
		env_.checkLive = [](const chat::SourceInfo &source) { return chat::checkLive(source); };
	if (!env_.clock)
		env_.clock = [] { return QDateTime::currentMSecsSinceEpoch(); };
	pool_.setMaxThreadCount(4);
	timer_.setInterval(2000);
	connect(&timer_, &QTimer::timeout, this, &ChatManager::tick);
	timer_.start();
	featuredTimer_.setSingleShot(true);
	connect(&featuredTimer_, &QTimer::timeout, this, &ChatManager::clearFeatured);
}

qint64 ChatManager::now() const
{
	return env_.clock();
}

// Locale lookup: the translator returns the key when it is missing (as obs_module_text does).
QString ChatManager::text(const QString &key) const
{
	return env_.translate ? env_.translate(key) : key;
}

void ChatManager::log(bool warning, const QString &line) const
{
	if (env_.log)
		env_.log(warning, line);
}

void ChatManager::load()
{
	const QJsonObject cfg = env_.store.load();
	config_ = cfg;
	filters_ = chat::FilterRules::fromJson(cfg.value("filters").toObject());
	demo_ = chat::testMessagesEnabled(cfg);
	voice_ = tts::VoiceSettings::fromJson(cfg.value("voice").toObject());
	chat::emotes::setEnabled(cfg.value("thirdPartyEmotes").toBool(true));
	configure(chat::chatEntriesFromJson(cfg), cfg.value("mode").toString() == "always" ? Mode::Always : Mode::Auto);
}

void ChatManager::save() const
{
	QJsonObject cfg = config_;
	chat::chatEntriesToJson(chats_, cfg);
	cfg.insert("mode", mode_ == Mode::Always ? "always" : "auto");
	cfg.insert("filters", filters_.toJson());
	if (!env_.store.save(cfg))
		log(true, QString("could not save %1").arg(env_.store.path()));
}

void ChatManager::setVoiceSettings(const tts::VoiceSettings &settings)
{
	if (settings == voice_ && config_.contains("voice"))
		return;
	const bool changed = settings != voice_;
	voice_ = settings;
	config_.insert("voice", voice_.toJson());
	save();
	if (changed)
		emit voiceSettingsChanged();
}

void ChatManager::migrateLegacyVoice(const QList<tts::LegacyVoiceSource> &sources)
{
	if (config_.contains("voice"))
		return;
	const std::optional<tts::VoiceMigration> migration = tts::migrateVoiceSources(sources);
	if (!migration)
		return;
	filters_.blockedWords = tts::mergeBlockedWords(filters_.blockedWords, migration->blockedWords);
	voice_ = migration->settings;
	config_.insert("voice", voice_.toJson());
	save();
	log(false, QString("voice settings taken from %1 voice source(s) saved in the scenes (voice %2)")
			   .arg(sources.size())
			   .arg(voice_.enabled ? "on" : "off"));
	emit filtersChanged(QString());
	emit voiceSettingsChanged();
}

void ChatManager::setVoiceOutputState(const QJsonObject &state)
{
	if (config_.value("voiceOutput").toObject() == state)
		return;
	config_.insert("voiceOutput", state);
	save();
}

void ChatManager::setWizardShown()
{
	if (wizardShown())
		return;
	config_.insert("wizardShown", true);
	save();
}

void ChatManager::setTestMessages(bool on)
{
	if (on == demo_ && config_.contains("testMessages"))
		return;
	demo_ = on;
	config_.insert("testMessages", on);
	configure(chats_, mode_);
	save();
	emit testMessagesChanged(on);
}

void ChatManager::setTwitchSetting(const QString &key, const QString &value)
{
	const QString clean = value.trimmed();
	if (clean == twitchSetting(key))
		return;
	if (clean.isEmpty())
		config_.remove(key);
	else
		config_.insert(key, clean);
	save();
	emit twitchTokensChanged();
	for (auto &s : sources_)
		if (s->info.platform == "twitch" && s->connector)
			disconnectSource(*s);
	tick();
}

void ChatManager::setThirdPartyEmotes(bool on)
{
	if (on == thirdPartyEmotes())
		return;
	config_.insert("thirdPartyEmotes", on);
	chat::emotes::setEnabled(on);
	save();
	// Los emotes se piden al conectar: se reconectan los chats que los usan.
	for (auto &s : sources_)
		if (s->connector && (s->info.platform == "twitch" || s->info.platform == "kick"))
			disconnectSource(*s);
	tick();
}

void ChatManager::storeTwitchTokens(const QString &token, const QString &refresh)
{
	if (token.isEmpty())
		return;
	config_.insert("twitchToken", token);
	if (!refresh.isEmpty())
		config_.insert("twitchRefreshToken", refresh);
	save();
	log(false, "Twitch token renewed");
	emit twitchTokensChanged();
}

QStringList ChatManager::twitchChannels() const
{
	QStringList out;
	for (const auto &s : sources_)
		if (s->info.platform == "twitch" && !out.contains(s->info.channel.toLower()))
			out << s->info.channel.toLower();
	return out;
}

bool ChatManager::twitchCanAct() const
{
	return !twitchToken().isEmpty() || !twitchSetting("twitchRefreshToken").isEmpty();
}

void ChatManager::twitchAction(const QString &channel, const QString &input)
{
	const chat::twitch::Command cmd = chat::twitch::parseCommand(input);
	if (cmd.kind == chat::twitch::Command::Invalid) {
		if (!cmd.error.key.isEmpty())
			emit twitchActionDone(false, chat::translate(cmd.error, env_.translate));
		return;
	}
	runTwitchAction(channel, QVariant::fromValue(cmd), QString(), QString());
}

void ChatManager::twitchModerate(const QJsonObject &message, const QString &action, int seconds)
{
	chat::twitch::Command cmd;
	cmd.user = message.value("author").toString();
	if (action == "delete")
		cmd.kind = chat::twitch::Command::Delete;
	else if (action == "ban")
		cmd.kind = chat::twitch::Command::Ban;
	else if (action == "unban")
		cmd.kind = chat::twitch::Command::Unban;
	else if (action == "timeout") {
		cmd.kind = chat::twitch::Command::Timeout;
		cmd.seconds = seconds > 0 ? seconds : 600;
	} else
		return;
	runTwitchAction(message.value("channel").toString(), QVariant::fromValue(cmd),
			message.value("authorId").toString(), message.value("id").toString());
}

void ChatManager::runTwitchAction(const QString &channel, const QVariant &command, const QString &userId,
				  const QString &messageId)
{
	const chat::twitch::ActionAuth auth{twitchToken(), twitchSetting("twitchRefreshToken"),
					    twitchSetting("twitchClientId"), twitchSetting("twitchClientSecret")};
	const auto cmd = command.value<chat::twitch::Command>();
	QPointer<ChatManager> self(this);
	pool_.start([self, auth, channel, cmd, userId, messageId] {
		const chat::twitch::ActionResult r = chat::twitch::runAction(auth, channel, cmd, userId, messageId);
		QMetaObject::invokeMethod(
			self,
			[self, r] {
				if (!self)
					return;
				if (!r.newToken.isEmpty())
					self->storeTwitchTokens(r.newToken, r.newRefreshToken);
				const QString text =
					r.message.key.isEmpty() ? QString() : chat::translate(r.message, self->env_.translate);
				if (!r.ok)
					self->log(false, "[twitch] " + chat::translate(r.message));
				emit self->twitchActionDone(r.ok, text);
			},
			Qt::QueuedConnection);
	});
}

void ChatManager::sendTestSupport()
{
	QJsonObject message = chat::testSupportMessage(testSupportIndex_++, QStringLiteral("demo"));
	message.insert("source", QStringLiteral("demo:demo"));
	receive(message);
}

void ChatManager::adoptLegacyPreview(bool legacyPreview)
{
	QMetaObject::invokeMethod(
		this,
		[this, legacyPreview] {
			if (chat::adoptLegacyPreview(config_, legacyPreview)) {
				log(false, "test messages turned on: a source had its sample messages enabled");
				demo_ = true;
				configure(chats_, mode_);
				save();
				emit testMessagesChanged(true);
			}
		},
		Qt::QueuedConnection);
}

QStringList ChatManager::configure(const QList<chat::ChatEntry> &chats, Mode mode)
{
	const bool demo = demo_;
	QList<chat::ChatEntry> clean;
	for (chat::ChatEntry e : chats) {
		e.entry = e.entry.trimmed();
		if (!e.entry.isEmpty())
			clean << e;
	}
	const chat::SourcePlan plan = chat::planSources(clean, demo);
	const std::vector<chat::SourceInfo> &wanted = plan.sources;
	QStringList errors;
	for (const chat::EntryProblem &p : plan.errors)
		errors << text(QString::fromUtf8(chat::entryErrorKey(p.code))).arg(p.arg);

	// Quita los que ya no están y añade los nuevos; los que siguen no se tocan.
	for (auto it = sources_.begin(); it != sources_.end();) {
		bool keep = false;
		for (const auto &w : wanted)
			keep = keep || w.key == (*it)->info.key;
		if (keep) {
			++it;
		} else {
			disconnectSource(**it);
			it = sources_.erase(it);
		}
	}
	// Same order as the list (the dock shows its chips in this order).
	std::vector<std::unique_ptr<Source>> ordered;
	for (const auto &w : wanted) {
		auto it = std::find_if(sources_.begin(), sources_.end(),
				       [&w](const std::unique_ptr<Source> &s) { return s && s->info.key == w.key; });
		if (it != sources_.end()) {
			ordered.push_back(std::move(*it));
		} else {
			auto s = std::make_unique<Source>();
			s->info = w;
			ordered.push_back(std::move(s));
		}
	}
	sources_ = std::move(ordered);

	chats_ = clean;
	errors_ = errors;
	mode_ = mode;
	tick();
	return errors;
}

void ChatManager::setStreaming(bool active, const QString &service)
{
	streaming_ = active;
	service_ = active ? service : QString();
	if (active) {
		// Las plataformas tardan en marcar el canal como en vivo: durante 3 minutos
		// lo comprobamos cada 15 s en lugar de cada minuto.
		boostUntil_ = now() + 180000;
		for (auto &s : sources_)
			s->nextCheck = 0;
	}
	tick();
}

void ChatManager::refresh()
{
	for (auto &s : sources_)
		s->nextCheck = 0;
	tick();
}

void ChatManager::clear()
{
	history_.clear();
	// Al limpiar el chat tampoco se puede volver a mostrar el último destacado.
	featured_.stashLast();
	emit cleared();
	clearFeatured();
}

bool ChatManager::undoClear()
{
	if (!history_.canRestore())
		return false;
	history_.restore();
	featured_.restoreLast();
	discardUndo();
	emit restored();
	return true;
}

void ChatManager::discardUndo()
{
	history_.discardUndo();
	featured_.discardStash();
}

void ChatManager::hideMessage(const QJsonObject &message)
{
	const QJsonObject deletion = chat::hideMessage(message);
	if (!deletion.isEmpty())
		applyDeletion(deletion);
}

void ChatManager::hideUser(const QJsonObject &message)
{
	const QString author = message.value("author").toString().trimmed();
	if (author.isEmpty())
		return;
	const QString folded = chat::foldText(author);
	const bool known = std::any_of(filters_.hiddenUsers.cbegin(), filters_.hiddenUsers.cend(),
				       [&folded](const QString &u) { return chat::foldText(u.trimmed()) == folded; });
	if (!known) {
		filters_.hiddenUsers.append(author);
		save();
		emit filtersChanged(author);
	}
	const QJsonObject deletion = chat::hideAuthor(message);
	if (!deletion.isEmpty())
		applyDeletion(deletion);
}

bool ChatManager::feature(const QString &id)
{
	const QJsonObject m = history_.find(id);
	if (m.isEmpty())
		return false;
	feature(m);
	return true;
}

void ChatManager::feature(const QJsonObject &message)
{
	if (message.isEmpty()) {
		clearFeatured();
		return;
	}
	const bool wasPaused = featured_.paused();
	featured_.show(message, now());
	armFeaturedTimer();
	emit featuredChanged(featured_.current());
	if (wasPaused)
		emit featuredPausedChanged(false);
}

void ChatManager::clearFeatured()
{
	featuredTimer_.stop();
	const bool wasPaused = featured_.paused();
	if (featured_.hide(now()))
		emit featuredChanged(featured_.current());
	if (wasPaused)
		emit featuredPausedChanged(false);
}

void ChatManager::setFeaturedPaused(bool paused)
{
	if (!featured_.setPaused(paused, now()))
		return;
	armFeaturedTimer();
	emit featuredPausedChanged(paused);
}

void ChatManager::armFeaturedTimer()
{
	featuredTimer_.stop();
	const std::optional<qint64> remaining = featured_.remainingMs(now());
	if (!remaining)
		return;
	if (*remaining <= 0)
		clearFeatured();
	else
		featuredTimer_.start(int(std::min<qint64>(*remaining, INT_MAX)));
}

void ChatManager::setFeaturedAutoHide(const QString &sourceId, const chat::FeaturedHidePolicy &policy)
{
	QMetaObject::invokeMethod(
		this,
		[this, sourceId, policy] {
			featured_.setPolicy(sourceId, policy);
			armFeaturedTimer();
		},
		Qt::QueuedConnection);
}

void ChatManager::removeFeaturedAutoHide(const QString &sourceId)
{
	QMetaObject::invokeMethod(
		this,
		[this, sourceId] {
			featured_.removePolicy(sourceId);
			armFeaturedTimer();
		},
		Qt::QueuedConnection);
}

void ChatManager::reshowLast()
{
	if (!featured_.last().isEmpty())
		feature(QJsonObject(featured_.last()));
}

void ChatManager::receive(QJsonObject object)
{
	if (object.value("type").toString() == "viewers") {
		if (Source *src = find(object.value("source").toString(), 0)) {
			const int viewers = object.value("viewers").toInt(-1);
			if (viewers >= 0 && viewers != src->viewers) {
				src->viewers = viewers;
				src->liveViewersAt = now();
				publishState();
			} else if (viewers >= 0) {
				src->liveViewersAt = now();
			}
		}
		return;
	}
	if (chat::isDeletion(object)) {
		applyDeletion(object);
		return;
	}
	if (chat::isChatEvent(object)) {
		applyChatEvent(object);
		return;
	}
	chat::localizeMessage(object, env_.translate);
	if (chat::isFiltered(object, filters_))
		return;
	history_.append(object);
	emit message(object);
}

void ChatManager::applyDeletion(QJsonObject deletion)
{
	deletion.insert("ids", history_.remove(deletion));
	// A moderated message cannot stay on screen nor come back with "show the last one again".
	if (featured_.forget(deletion))
		clearFeatured();
	emit deleted(deletion);
}

void ChatManager::applyChatEvent(QJsonObject event)
{
	const QString key = event.value("source").toString() + '|' + event.value("type").toString();
	if (event.value("remove").toBool()) {
		if (!events_.remove(key))
			return;
	} else {
		// El mensaje fijado se traduce y se filtra como cualquier otro.
		if (event.contains("message")) {
			QJsonObject pinned = event.value("message").toObject();
			pinned.insert("source", event.value("source"));
			chat::localizeMessage(pinned, env_.translate);
			if (chat::isFiltered(pinned, filters_))
				return;
			event.insert("message", pinned);
		}
		if (events_.value(key) == event)
			return;
		events_.insert(key, event);
	}
	emit chatEvent(event);
}

void ChatManager::dropChatEvents(const QString &source)
{
	for (auto it = events_.begin(); it != events_.end();) {
		if (it.key().startsWith(source + '|')) {
			QJsonObject removal = chat::removeEvent(it->value("type").toString(), it->value("platform").toString());
			removal.insert("source", source);
			it = events_.erase(it);
			emit chatEvent(removal);
		} else {
			++it;
		}
	}
}

QJsonArray ChatManager::chatEvents() const
{
	QJsonArray out;
	for (const QJsonObject &e : events_)
		out.append(e);
	return out;
}

bool ChatManager::wants(const Source &s) const
{
	if (mode_ == Mode::Always || s.info.platform == "demo")
		return true;
	return s.live == 1 || (s.live == -1 && streaming_);
}

ChatManager::Source *ChatManager::find(const QString &key, quint64 generation)
{
	for (auto &s : sources_)
		if (s->info.key == key && (generation == 0 || s->generation == generation))
			return s.get();
	return nullptr;
}

void ChatManager::connectSource(Source &s)
{
	const QString key = s.info.key;
	const quint64 gen = s.generation = nextGeneration_++;
	QPointer<ChatManager> self(this);

	auto post = [self, key](QJsonObject msg) {
		msg.insert("source", key);
		QMetaObject::invokeMethod(
			self,
			[self, msg] {
				if (self)
					self->receive(msg);
			},
			Qt::QueuedConnection);
	};
	auto report = [self, key, gen](const QString &status, const chat::Text &detail) {
		QMetaObject::invokeMethod(
			self,
			[self, key, gen, status, detail] {
				if (!self)
					return;
				if (Source *src = self->find(key, gen)) {
					src->status = status;
					src->detail = chat::translate(detail, self->env_.translate).left(200);
					if (status == "error")
						self->log(false, QString("[%1] %2").arg(key, chat::translate(detail)));
					self->publishState();
				}
			},
			Qt::QueuedConnection);
	};

	s.status = "connecting";
	s.detail.clear();
	chat::SourceInfo info = s.info;
	if (info.platform == "twitch") {
		info.token = twitchToken();
		info.refreshToken = twitchSetting("twitchRefreshToken");
		info.clientId = twitchSetting("twitchClientId");
		info.clientSecret = twitchSetting("twitchClientSecret");
		// Token renovado por el conector: se guarda sin reconectar (la conexión ya lo usa).
		info.onTokens = [self](const QString &token, const QString &refresh) {
			QMetaObject::invokeMethod(
				self,
				[self, token, refresh] {
					if (self)
						self->storeTwitchTokens(token, refresh);
				},
				Qt::QueuedConnection);
		};
	}
	s.connector = env_.createConnector(info, post, report);
	s.connector->start();
}

void ChatManager::disconnectSource(Source &s)
{
	if (s.connector) {
		s.connector->stop();
		retired_.push_back(std::move(s.connector));
		s.connector.reset();
	}
	s.generation = 0;
	s.status = "idle";
	s.detail.clear();
	dropChatEvents(s.info.key);
}

void ChatManager::reapRetired(bool wait)
{
	for (auto it = retired_.begin(); it != retired_.end();) {
		if (wait || (*it)->finished()) {
			(*it)->join();
			it = retired_.erase(it);
		} else {
			++it;
		}
	}
}

void ChatManager::tick()
{
	if (shutdown_)
		return;
	const qint64 t = now();
	QPointer<ChatManager> self(this);

	for (auto &sp : sources_) {
		Source &s = *sp;
		if (!s.checking && t >= s.nextCheck) {
			// En vivo se consulta cada 30 s para tener los espectadores al día.
			s.checking = true;
			s.nextCheck = t + (t < boostUntil_ ? 15000 : s.live == 1 ? 30000 : 60000);
			const chat::SourceInfo info = s.info;
			const auto checkLive = env_.checkLive;
			pool_.start([self, info, checkLive] {
				chat::LiveResult r = checkLive(info);
				QMetaObject::invokeMethod(
					self,
					[self, info, r] {
						if (!self)
							return;
						if (Source *src = self->find(info.key, 0)) {
							src->checking = false;
							const qint64 at = self->now();
							const bool realtime = at - src->liveViewersAt < 90000;
							if (r.live == -1 && src->live == 1 &&
							    (realtime || at - src->lastLiveOk < 180000)) {
								// Una consulta fallida (TikTok la bloquea a ratos) no borra
								// un directo que seguía en vivo ni sus espectadores.
							} else {
								src->live = r.live;
								if (r.live == 1) {
									src->lastLiveOk = at;
									// El recuento en tiempo real manda; si no, el de la consulta.
									if (!realtime && r.viewers >= 0)
										src->viewers = r.viewers;
									else if (src->viewers < 0)
										src->viewers = r.viewers;
								} else {
									src->viewers = -1;
								}
							}
							if (src->info.platform == "youtube" && !src->info.videoFixed)
								src->info.extra = r.videoId;
							self->tick();
						}
					},
					Qt::QueuedConnection);
			});
		}
		const bool want = wants(s);
		if (want && !s.connector)
			connectSource(s);
		else if (!want && s.connector)
			disconnectSource(s);
	}
	reapRetired(false);
	publishState();
}

QJsonObject ChatManager::state() const
{
	QJsonArray sources;
	QStringList live;
	int viewers = -1;
	for (const auto &s : sources_) {
		if (s->viewers >= 0 && s->info.platform != "demo")
			viewers = std::max(viewers, 0) + s->viewers;
		sources.append(QJsonObject{
			{"key", s->info.key},
			{"platform", s->info.platform},
			{"channel", s->info.channel},
			{"live", s->live},
			{"viewers", s->viewers},
			{"status", s->status},
			{"detail", s->detail},
		});
		if (s->live == 1 && s->info.platform != "demo" && !live.contains(s->info.platform))
			live << s->info.platform;
	}
	std::sort(live.begin(), live.end(),
		  [](const QString &a, const QString &b) { return platforms::order(a) < platforms::order(b); });
	bool multiService = false;
	for (const char *word : kMultiServices)
		multiService = multiService || service_.contains(QLatin1String(word), Qt::CaseInsensitive);
	return QJsonObject{
		{"mode", mode_ == Mode::Always ? "always" : "auto"},
		{"streaming", streaming_},
		{"service", service_},
		{"multistream", live.size() > 1 || (streaming_ && multiService)},
		{"livePlatforms", QJsonArray::fromStringList(live)},
		{"viewers", viewers},
		{"sources", sources},
		{"errors", QJsonArray::fromStringList(errors_)},
	};
}

QJsonArray ChatManager::history() const
{
	return history_.messages();
}

void ChatManager::publishState()
{
	QJsonObject st = state();
	if (st != lastState_) {
		lastState_ = st;
		emit stateChanged(st);
	}
}

void ChatManager::shutdown()
{
	if (shutdown_)
		return;
	shutdown_ = true;
	timer_.stop();
	featuredTimer_.stop();
	for (auto &s : sources_)
		disconnectSource(*s);
	// Los hilos no pueden seguir vivos cuando OBS descarga el plugin.
	reapRetired(true);
	pool_.waitForDone();
}
