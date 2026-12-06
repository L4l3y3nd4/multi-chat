// Twitch: IRC sobre WebSocket, anónimo y de solo lectura (chat, bits, suscripciones, regalos, raids).
// Con un token OAuth del streamer, además EventSub para seguidores y canjes de puntos, que el IRC
// anónimo no recibe.

#include "platforms.hpp"
#include "message.hpp"

#include <QJsonDocument>
#include <QRandomGenerator>
#include <QSet>
#include <QUrl>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#include <algorithm>
#include <tuple>
#include <vector>

namespace chat {
namespace twitch {

namespace {

const char *const kIrcUrl = "wss://irc-ws.chat.twitch.tv:443";
// Client-ID público del sitio web de Twitch, para saber si un canal está en vivo sin cuenta.
const char *const kGqlClientId = "kimne78kx3ncx6brgo4mv6wki5h1ko";

QString emoteUrl(const QString &id)
{
	return QStringLiteral("https://static-cdn.jtvnw.net/emoticons/v2/%1/default/dark/2.0").arg(id);
}

QString unescapeTag(const QString &v)
{
	QString out;
	out.reserve(v.size());
	for (int i = 0; i < v.size(); ++i) {
		QChar c = v[i];
		if (c == '\\' && i + 1 < v.size()) {
			QChar n = v[++i];
			if (n == 's')
				out += ' ';
			else if (n == ':')
				out += ';';
			else if (n == 'r')
				out += '\r';
			else if (n == 'n')
				out += '\n';
			else
				out += n;
		} else {
			out += c;
		}
	}
	return out;
}

QStringList badges(const QString &tag)
{
	QStringList out;
	for (const QString &b : tag.split(',', Qt::SkipEmptyParts)) {
		QString name = b.section('/', 0, 0);
		if (name == "broadcaster")
			name = "owner";
		else if (name == "founder")
			name = "subscriber";
		else if (name == "partner")
			name = "verified";
		else if (name != "moderator" && name != "vip" && name != "subscriber" && name != "staff")
			continue;
		if (!out.contains(name))
			out << name;
	}
	return out;
}

} // namespace

IrcMessage parseIrc(const QString &input)
{
	IrcMessage msg;
	QString line = input;
	if (line.startsWith('@')) {
		qsizetype sp = line.indexOf(' ');
		const QString raw = line.mid(1, sp < 0 ? -1 : sp - 1);
		line = sp < 0 ? QString() : line.mid(sp + 1);
		for (const QString &kv : raw.split(';')) {
			qsizetype eq = kv.indexOf('=');
			if (eq < 0)
				msg.tags.insert(kv, QString());
			else
				msg.tags.insert(kv.left(eq), unescapeTag(kv.mid(eq + 1)));
		}
	}
	if (line.startsWith(':')) {
		qsizetype sp = line.indexOf(' ');
		msg.prefix = line.mid(1, sp < 0 ? -1 : sp - 1);
		line = sp < 0 ? QString() : line.mid(sp + 1);
	}
	QString trailing;
	bool hasTrailing = false;
	qsizetype t = line.indexOf(" :");
	if (t >= 0) {
		trailing = line.mid(t + 2);
		line = line.left(t);
		hasTrailing = true;
	} else if (line.startsWith(':')) {
		trailing = line.mid(1);
		line.clear();
		hasTrailing = true;
	}
	msg.params = line.split(' ', Qt::SkipEmptyParts);
	if (!msg.params.isEmpty())
		msg.command = msg.params.takeFirst();
	if (hasTrailing)
		msg.params << trailing;
	return msg;
}

QJsonArray splitEmotes(const QString &body, const QString &emotesTag)
{
	// Twitch da las posiciones en puntos de código, no en unidades UTF-16.
	const QList<uint> cps = body.toUcs4();
	std::vector<std::tuple<int, int, QString>> ranges;
	for (const QString &spec : emotesTag.split('/', Qt::SkipEmptyParts)) {
		const QString id = spec.section(':', 0, 0);
		for (const QString &pos : spec.section(':', 1).split(',', Qt::SkipEmptyParts)) {
			bool ok1 = false, ok2 = false;
			int a = pos.section('-', 0, 0).toInt(&ok1);
			int b = pos.section('-', 1, 1).toInt(&ok2);
			if (ok1 && ok2)
				ranges.emplace_back(a, b, id);
		}
	}
	std::sort(ranges.begin(), ranges.end());

	auto slice = [&](qsizetype from, qsizetype to) {
		return QString::fromUcs4(reinterpret_cast<const char32_t *>(cps.constData()) + from, to - from);
	};
	QJsonArray parts;
	qsizetype cur = 0;
	for (const auto &[a, b, id] : ranges) {
		if (a < cur || b >= cps.size() || b < a)
			continue;
		if (a > cur)
			parts.append(textPart(slice(cur, a)));
		parts.append(emotePart(emoteUrl(id), slice(a, b + 1)));
		cur = b + 1;
	}
	if (cur < cps.size())
		parts.append(textPart(slice(cur, cps.size())));
	return parts;
}

QJsonObject toMessage(const IrcMessage &msg, const QString &channel)
{
	QString author = msg.tags.value("display-name");
	if (author.isEmpty())
		author = msg.prefix.section('!', 0, 0);

	MessageOptions o;
	o.color = msg.tags.value("color");
	o.badges = badges(msg.tags.value("badges"));
	o.id = msg.tags.value("id");
	o.authorId = msg.tags.value("user-id");

	if (msg.command == "PRIVMSG") {
		QString body = msg.params.isEmpty() ? QString() : msg.params.last();
		if (body.startsWith("\x01"
				    "ACTION ") &&
		    body.endsWith('\x01')) {
			body = body.mid(8, body.size() - 9);
			o.action = true;
		}
		const QString bits = msg.tags.value("bits");
		const QString msgId = msg.tags.value("msg-id");
		if (!bits.isEmpty()) {
			// Bits: con línea de sistema para que también se lean en voz alta.
			o.kind = "highlight";
			o.amount = bits + " bits";
			o.systemText = Text{"Event.Bits", {author, bits}};
		} else if (!msg.tags.value("custom-reward-id").isEmpty()) {
			// Canje de puntos con texto. El IRC no dice el nombre de la recompensa (EventSub sí).
			o.kind = "highlight";
			o.systemText = Text{"Event.RewardUnnamed", {author, QString()}};
		} else if (msgId == "highlighted-message") {
			o.kind = "highlight";
			o.systemText = Text{"Event.Highlighted", {author}};
		} else if (msgId == "gigantified-emote-message") {
			o.kind = "highlight";
			o.systemText = Text{"Event.Gigantified", {author}};
		}
		return makeMessage("twitch", channel, author, splitEmotes(body, msg.tags.value("emotes")), o);
	}
	if (msg.command == "USERNOTICE") {
		const QString body = msg.params.size() > 1 ? msg.params.last() : QString();
		const QString msgId = msg.tags.value("msg-id");
		// Cada regalo de una tanda (submysterygift) llega también suelto: basta con el aviso de la tanda.
		if ((msgId == "subgift" || msgId == "anonsubgift") &&
		    !msg.tags.value("msg-param-community-gift-id").isEmpty())
			return {};
		o.kind = "highlight";
		o.system = msg.tags.value("system-msg");
		const bool anonymous = msg.tags.value("login") == "ananonymousgifter" || msgId == "anonsubgift" ||
				       msgId == "anonsubmysterygift";
		const int months = msg.tags.value("msg-param-cumulative-months").toInt();
		const QString recipient = msg.tags.value("msg-param-recipient-display-name");
		const int giftCount = msg.tags.value("msg-param-mass-gift-count").toInt();
		const QString raider = msg.tags.value("msg-param-displayName");
		const QString viewers = msg.tags.value("msg-param-viewerCount");
		if ((msgId == "sub" || msgId == "resub") && months > 0) {
			o.systemText = months > 1 ? Text{"Event.SubMonths", {author, QString::number(months)}}
						  : Text{"Event.Sub", {author}};
		} else if ((msgId == "subgift" || msgId == "anonsubgift") && !recipient.isEmpty()) {
			o.systemText = anonymous ? Text{"Event.GiftSubAnonymousTo", {recipient}}
						 : Text{"Event.GiftSubTo", {author, recipient}};
		} else if ((msgId == "submysterygift" || msgId == "anonsubmysterygift") && giftCount > 0) {
			if (anonymous)
				o.systemText = giftCount == 1
						       ? Text{"Event.GiftSubAnonymous", {}}
						       : Text{"Event.GiftSubsAnonymous", {QString::number(giftCount)}};
			else
				o.systemText = giftCount == 1
						       ? Text{"Event.GiftSub", {author}}
						       : Text{"Event.GiftSubs", {author, QString::number(giftCount)}};
		} else if (msgId == "raid" && !viewers.isEmpty()) {
			const QString who = raider.isEmpty() ? author : raider;
			o.systemText = viewers == "1" ? Text{"Event.RaidOne", {who}}
						      : Text{"Event.Raid", {who, viewers}};
		}
		return makeMessage("twitch", channel, author,
				   body.isEmpty() ? QJsonArray() : splitEmotes(body, msg.tags.value("emotes")), o);
	}
	return {};
}

QJsonObject toDeletion(const IrcMessage &msg)
{
	if (msg.command == "CLEARMSG") {
		// @login=ronni;target-msg-id=abc :tmi.twitch.tv CLEARMSG #chan :text
		const QString id = msg.tags.value("target-msg-id");
		return id.isEmpty() ? QJsonObject() : deleteMessage("twitch", id);
	}
	if (msg.command == "CLEARCHAT") {
		// With a trailing user it is a ban or timeout (target-user-id); without one, a full clear.
		if (msg.params.size() < 2)
			return clearChannel("twitch");
		return deleteAuthor("twitch", msg.tags.value("target-user-id"), msg.params.last());
	}
	return {};
}

QJsonObject eventSubMessage(const QJsonObject &message, const QString &channel)
{
	const QJsonObject metadata = message.value("metadata").toObject();
	if (metadata.value("message_type").toString() != "notification")
		return {};
	const QJsonObject payload = message.value("payload").toObject();
	const QString type = payload.value("subscription").toObject().value("type").toString();
	const QJsonObject event = payload.value("event").toObject();
	QString author = event.value("user_name").toString();
	if (author.isEmpty())
		author = event.value("user_login").toString();
	if (author.isEmpty())
		return {};

	MessageOptions o;
	o.kind = "highlight";
	o.authorId = event.value("user_id").toString();
	o.id = event.value("id").toString();
	if (o.id.isEmpty())
		o.id = metadata.value("message_id").toString();
	QJsonArray parts;

	if (type == "channel.follow") {
		o.systemText = Text{"Event.Follow", {author}};
	} else if (type == "channel.channel_points_custom_reward_redemption.add") {
		const QJsonObject reward = event.value("reward").toObject();
		const QString title = reward.value("title").toString();
		const int cost = reward.value("cost").toInt();
		o.systemText = title.isEmpty() ? Text{"Event.RewardUnnamed", {author, QString()}}
					       : Text{"Event.Reward", {author, QString(), title}};
		if (cost > 0)
			o.amount = QString::number(cost) + " pts";
		const QString input = event.value("user_input").toString().trimmed();
		if (!input.isEmpty())
			parts.append(textPart(input));
	} else if (type == "channel.channel_points_automatic_reward_redemption.add") {
		// Las automáticas con mensaje (destacar, emote gigante, saltar modo sub) ya llegan por IRC.
		const QJsonObject reward = event.value("reward").toObject();
		const QString kind = reward.value("type").toString();
		if (!kind.contains("emote_unlock"))
			return {};
		o.systemText = Text{"Event.EmoteUnlock", {author}};
		const int cost = reward.value("channel_points").toInt(reward.value("cost").toInt());
		if (cost > 0)
			o.amount = QString::number(cost) + " pts";
	} else {
		return {};
	}
	return makeMessage("twitch", channel, author, parts, o);
}

RefreshResult parseRefresh(const QJsonObject &response)
{
	RefreshResult r;
	if (response.contains("success") && !response.value("success").toBool())
		return r;
	r.accessToken = response.value("access_token").toString();
	r.refreshToken = response.value("refresh_token").toString();
	r.expiresIn = response.value("expires_in").toInt();
	return r;
}

TokenInfo parseValidate(const QJsonObject &response)
{
	TokenInfo t;
	t.clientId = response.value("client_id").toString();
	t.userId = response.value("user_id").toString();
	t.login = response.value("login").toString();
	for (const QJsonValue v : response.value("scopes").toArray())
		t.scopes << v.toString();
	return t;
}

LiveResult checkLive(const QString &channel)
{
	LiveResult r;
	QString login;
	for (QChar c : channel.toLower())
		if (c.isLetterOrNumber() || c == '_')
			login += c;
	QJsonObject query{{"query", QStringLiteral("query{user(login:\"%1\"){stream{id viewersCount}}}").arg(login)}};
	net::Response res = net::postJson("https://gql.twitch.tv/gql",
					  QJsonDocument(query).toJson(QJsonDocument::Compact).toStdString(),
					  {{"Client-Id", kGqlClientId}});
	if (!res.ok())
		return r;
	QJsonObject user = QJsonDocument::fromJson(QByteArray::fromStdString(res.body))
				   .object()
				   .value("data")
				   .toObject()
				   .value("user")
				   .toObject();
	if (user.isEmpty())
		return r;
	const QJsonValue stream = user.value("stream");
	r.live = stream.isObject() ? 1 : 0;
	if (stream.isObject())
		r.viewers = stream.toObject().value("viewersCount").toInt(-1);
	return r;
}

Profile profileFromGql(const QJsonObject &response)
{
	const QJsonObject user = response.value("data").toObject().value("user").toObject();
	return {user.value("displayName").toString(), user.value("profileImageURL").toString()};
}

Profile fetchProfile(const QString &channel)
{
	QString login;
	for (QChar c : channel.toLower())
		if (c.isLetterOrNumber() || c == '_')
			login += c;
	QJsonObject query{{"query", QStringLiteral("query{user(login:\"%1\"){displayName profileImageURL(width:70)}}")
					    .arg(login)}};
	net::Response res = net::postJson("https://gql.twitch.tv/gql",
					  QJsonDocument(query).toJson(QJsonDocument::Compact).toStdString(),
					  {{"Client-Id", kGqlClientId}});
	if (!res.ok()) {
		Profile failed;
		failed.failed = isLookupFailure(res.status);
		return failed;
	}
	return profileFromGql(QJsonDocument::fromJson(QByteArray::fromStdString(res.body)).object());
}

class TwitchConnector : public Connector {
public:
	using Connector::Connector;

protected:
	void session() override
	{
		const QString chan = source_.channel.toLower();
		{
			std::lock_guard<std::mutex> lock(noteMutex_);
			ircConnected_ = false;
		}
		auto ws = openSocket(kIrcUrl);
		ws->send("CAP REQ :twitch.tv/tags twitch.tv/commands");
		ws->send("PASS SCHMOOPIIE");
		ws->send("NICK justinfan" + std::to_string(QRandomGenerator::global()->bounded(10000, 99999)));
		ws->send("JOIN #" + chan.toStdString());

		// Seguidores y canjes: solo con token. Vive lo que dura esta sesión del IRC.
		{
			std::lock_guard<std::mutex> lock(authMutex_);
			if (!authLoaded_) {
				accessToken_ = source_.token.trimmed();
				refresh_ = source_.refreshToken.trimmed();
				authLoaded_ = true;
			}
		}
		std::unique_ptr<EventSub> events;
		if (!source_.token.trimmed().isEmpty() || !source_.refreshToken.trimmed().isEmpty())
			events = std::make_unique<EventSub>(this, chan);

		std::string data;
		while (!stopped()) {
			if (ws->receive(data) == net::WebSocket::Result::Closed) {
				if (stopped())
					return;
				throw ChatError(Text{"Error.Closed", {"Twitch"}});
			}
			for (const QString &line : QString::fromUtf8(data).split("\r\n", Qt::SkipEmptyParts)) {
				IrcMessage msg = parseIrc(line);
				if (msg.command == "PING") {
					ws->send("PONG :" + (msg.params.isEmpty() ? std::string("tmi.twitch.tv")
										  : msg.params.last().toStdString()));
				} else if (msg.command == "ROOMSTATE" || msg.command == "366") {
					{
						std::lock_guard<std::mutex> lock(noteMutex_);
						ircConnected_ = true;
					}
					reportConnected();
				} else if (msg.command == "RECONNECT") {
					throw ChatError(Text{"Error.Reconnect", {"Twitch"}});
				} else if (msg.command == "NOTICE" &&
					   msg.tags.value("msg-id").startsWith("msg_channel_suspended")) {
					throw ChatError(Text{"Error.Suspended", {}});
				} else if (msg.command == "CLEARMSG" || msg.command == "CLEARCHAT") {
					QJsonObject d = toDeletion(msg);
					if (!d.isEmpty())
						post_(d);
				} else {
					// Con EventSub activo, el canje con texto llega por ahí con el nombre de la recompensa.
					if (msg.command == "PRIVMSG" && rewardsByEventSub_ &&
					    !msg.tags.value("custom-reward-id").isEmpty())
						continue;
					QJsonObject m = toMessage(msg, chan);
					if (!m.isEmpty())
						post_(m);
				}
			}
		}
	}

private:
	// "connected", con el aviso de EventSub como detalle si algo falló (el chat sigue funcionando).
	void reportConnected()
	{
		Text note;
		{
			std::lock_guard<std::mutex> lock(noteMutex_);
			if (!ircConnected_)
				return;
			note = eventsNote_;
		}
		report_("connected", note);
	}
	void setEventsNote(const Text &note)
	{
		{
			std::lock_guard<std::mutex> lock(noteMutex_);
			eventsNote_ = note;
		}
		reportConnected();
	}

	// EventSub por WebSocket: https://dev.twitch.tv/docs/eventsub/handling-websocket-events
	class EventSub {
	public:
		EventSub(TwitchConnector *owner, QString channel)
			: owner_(owner),
			  channel_(std::move(channel)),
			  thread_([this] { run(); })
		{
		}
		~EventSub()
		{
			{
				std::lock_guard<std::mutex> lock(mutex_);
				done_ = true;
			}
			cv_.notify_all();
			closeSocket();
			thread_.join();
			owner_->rewardsByEventSub_ = false;
		}

	private:
		bool finished() const { return done_ || owner_->stopped(); }
		bool sleep(int ms)
		{
			std::unique_lock<std::mutex> lock(mutex_);
			cv_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return finished(); });
			return finished();
		}
		void closeSocket()
		{
			std::shared_ptr<net::WebSocket> ws;
			{
				std::lock_guard<std::mutex> lock(mutex_);
				ws.swap(ws_);
			}
			if (ws)
				ws->close();
		}
		std::shared_ptr<net::WebSocket> open(const std::string &url)
		{
			std::string error;
			auto ws = net::connectWebSocket(url, {}, error);
			if (!ws)
				return nullptr;
			std::lock_guard<std::mutex> lock(mutex_);
			if (done_) {
				ws->close();
				return nullptr;
			}
			ws_ = ws;
			return ws;
		}
		net::Headers helixHeaders() const
		{
			return {{"Client-Id", token_.clientId.toStdString()},
				{"Authorization", "Bearer " + bearer_.toStdString()}};
		}

		// Valida el token y busca el id del canal. false = no se puede seguir (aviso ya puesto).
		net::Response validate()
		{
			return net::get("https://id.twitch.tv/oauth2/validate",
					{{"Authorization", "OAuth " + bearer_.toStdString()}});
		}

		// Renueva el token con el refresh token: con la app propia directamente en Twitch, si no
		// con TwitchTokenGenerator (la app con la que se generó). true = hay token nuevo.
		bool refresh()
		{
			QString refreshToken;
			{
				std::lock_guard<std::mutex> lock(owner_->authMutex_);
				refreshToken = owner_->refresh_;
			}
			if (refreshToken.isEmpty())
				return false;
			const SourceInfo &src = owner_->source_;
			net::Response res;
			if (!src.clientId.trimmed().isEmpty() && !src.clientSecret.trimmed().isEmpty()) {
				const QByteArray form =
					"grant_type=refresh_token&refresh_token=" + QUrl::toPercentEncoding(refreshToken) +
					"&client_id=" + QUrl::toPercentEncoding(src.clientId.trimmed()) +
					"&client_secret=" + QUrl::toPercentEncoding(src.clientSecret.trimmed());
				res = net::request("POST", "https://id.twitch.tv/oauth2/token",
						   {{"Content-Type", "application/x-www-form-urlencoded"}}, form.toStdString());
			} else {
				const QJsonObject body{{"refresh_token", refreshToken}};
				res = net::postJson("https://twitchtokengenerator.com/api/v2/tokens/refresh",
						    QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString());
			}
			if (!res.ok())
				return false;
			const RefreshResult r = parseRefresh(parseJson(res.body));
			if (r.accessToken.isEmpty())
				return false;
			{
				std::lock_guard<std::mutex> lock(owner_->authMutex_);
				owner_->accessToken_ = r.accessToken;
				if (!r.refreshToken.isEmpty())
					owner_->refresh_ = r.refreshToken;
				refreshToken = owner_->refresh_;
			}
			bearer_ = r.accessToken;
			if (src.onTokens)
				src.onTokens(r.accessToken, refreshToken);
			return true;
		}

		// Valida el token (lo renueva si caducó o está por caducar) y busca el id del canal.
		// false = no se puede seguir (aviso ya puesto si es por el token).
		bool prepare()
		{
			{
				std::lock_guard<std::mutex> lock(owner_->authMutex_);
				bearer_ = owner_->accessToken_;
			}
			if (bearer_.startsWith("oauth:", Qt::CaseInsensitive))
				bearer_ = bearer_.mid(6);
			net::Response res = validate();
			if (res.status == 401 && refresh())
				res = validate();
			if (res.status == 401) {
				owner_->setEventsNote(Text{"Detail.TwitchTokenInvalid", {}});
				return false;
			}
			if (!res.ok())
				return false;
			QJsonObject info = parseJson(res.body);
			// Le quedan menos de 15 minutos: mejor renovarlo ya que a mitad del directo.
			if (info.contains("expires_in") && info.value("expires_in").toInt() < 15 * 60 && refresh()) {
				res = validate();
				if (res.ok())
					info = parseJson(res.body);
			}
			token_ = parseValidate(info);
			if (token_.clientId.isEmpty() || token_.userId.isEmpty())
				return false;
			res = net::get("https://api.twitch.tv/helix/users?login=" +
					       QUrl::toPercentEncoding(channel_).toStdString(),
				       helixHeaders());
			if (!res.ok())
				return false;
			broadcasterId_ =
				parseJson(res.body).value("data").toArray().at(0).toObject().value("id").toString();
			return !broadcasterId_.isEmpty();
		}

		// Suscribe lo que el token permite y deja un aviso con los permisos que faltan.
		void subscribe(const QString &sessionId)
		{
			struct Sub {
				const char *type, *version, *scope;
				bool needsBroadcaster;
			};
			const Sub subs[] = {
				{"channel.follow", "2", "moderator:read:followers", false},
				{"channel.channel_points_custom_reward_redemption.add", "1", "channel:read:redemptions",
				 true},
				{"channel.channel_points_automatic_reward_redemption.add", "2",
				 "channel:read:redemptions", true},
			};
			QStringList missing;
			bool rewards = false;
			for (const Sub &sub : subs) {
				if (!token_.scopes.contains(sub.scope) ||
				    (sub.needsBroadcaster && token_.userId != broadcasterId_)) {
					if (!missing.contains(sub.scope))
						missing << sub.scope;
					continue;
				}
				QJsonObject condition{{"broadcaster_user_id", broadcasterId_}};
				if (QString(sub.type) == "channel.follow")
					condition.insert("moderator_user_id", token_.userId);
				const QJsonObject body{
					{"type", sub.type},
					{"version", sub.version},
					{"condition", condition},
					{"transport", QJsonObject{{"method", "websocket"}, {"session_id", sessionId}}}};
				net::Response res =
					net::postJson("https://api.twitch.tv/helix/eventsub/subscriptions",
						      QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(),
						      helixHeaders());
				if (res.ok() || res.status == 409) {
					if (sub.needsBroadcaster)
						rewards = true;
				} else if (!missing.contains(sub.scope)) {
					missing << sub.scope;
				}
			}
			owner_->rewardsByEventSub_ = rewards;
			owner_->setEventsNote(
				missing.isEmpty() ? Text() : Text{"Detail.TwitchTokenScopes", {missing.join(", ")}});
		}

		static QJsonObject parseJson(const std::string &body)
		{
			return QJsonDocument::fromJson(QByteArray::fromStdString(body)).object();
		}

		void run()
		{
			int backoff = 5000;
			while (!finished()) {
				if (!prepare()) {
					// Token mal o sin red: reintentar más tarde sin molestar al chat.
					if (sleep(10 * 60 * 1000))
						return;
					continue;
				}
				std::string url = "wss://eventsub.wss.twitch.tv/ws?keepalive_timeout_seconds=30";
				bool subscribed = false;
				auto ws = open(url);
				while (ws && !finished()) {
					std::string raw;
					if (ws->receive(raw) == net::WebSocket::Result::Closed)
						break;
					const QJsonObject m = parseJson(raw);
					const QString type =
						m.value("metadata").toObject().value("message_type").toString();
					if (type == "session_welcome") {
						backoff = 5000;
						if (!subscribed) {
							subscribe(m.value("payload")
									  .toObject()
									  .value("session")
									  .toObject()
									  .value("id")
									  .toString());
							subscribed = true;
						}
					} else if (type == "session_reconnect") {
						// Las suscripciones pasan solas a la nueva conexión.
						url = m.value("payload")
							      .toObject()
							      .value("session")
							      .toObject()
							      .value("reconnect_url")
							      .toString()
							      .toStdString();
						auto next = open(url);
						ws->close();
						ws = next;
					} else if (type == "notification") {
						const QString id =
							m.value("metadata").toObject().value("message_id").toString();
						if (seen_.contains(id))
							continue;
						if (seen_.size() > 500)
							seen_.clear();
						seen_.insert(id);
						QJsonObject msg = eventSubMessage(m, channel_);
						if (!msg.isEmpty())
							owner_->post_(msg);
					}
				}
				closeSocket();
				owner_->rewardsByEventSub_ = false;
				if (sleep(backoff))
					return;
				backoff = std::min(backoff * 2, 120000);
			}
		}

		TwitchConnector *owner_;
		QString channel_;
		QString bearer_, broadcasterId_;
		TokenInfo token_;
		QSet<QString> seen_;
		std::mutex mutex_;
		std::condition_variable cv_;
		bool done_ = false;
		std::shared_ptr<net::WebSocket> ws_;
		std::thread thread_; // el último: arranca cuando lo demás ya existe
	};

	// Token y refresh token vigentes: empiezan con los de los ajustes y cambian al renovar, para
	// que una reconexión no vuelva al token caducado.
	std::mutex authMutex_;
	QString accessToken_, refresh_;
	bool authLoaded_ = false;

	std::mutex noteMutex_;
	bool ircConnected_ = false;
	Text eventsNote_;
	std::atomic<bool> rewardsByEventSub_{false};
};

std::shared_ptr<Connector> create(const SourceInfo &s, Connector::PostFn post, Connector::ReportFn report)
{
	return std::make_shared<TwitchConnector>(s, std::move(post), std::move(report));
}

} // namespace twitch
} // namespace chat
