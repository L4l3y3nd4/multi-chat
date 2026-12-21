// Twitch: IRC sobre WebSocket, anónimo y de solo lectura.

#include "platforms.hpp"
#include "message.hpp"
#include "emotes.hpp"
#include <QUrl>

#include <QDateTime>
#include <QJsonDocument>
#include <QRandomGenerator>

#include <algorithm>
#include <mutex>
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

// El rol que representa una insignia (lo que badges() pone en la lista), o vacío.
QString roleOf(const QString &set)
{
	if (set == "broadcaster")
		return "owner";
	if (set == "founder" || set == "subscriber")
		return "subscriber";
	if (set == "moderator" || set == "vip" || set == "staff")
		return set;
	if (set == "partner")
		return "verified";
	return {};
}

std::mutex globalBadgesMutex;
BadgeSet globalBadgesCache;
qint64 globalBadgesAt = 0;

QJsonArray gqlBadges(const QString &query, const QStringList &path)
{
	const net::Response res = net::postJson(
		"https://gql.twitch.tv/gql", QJsonDocument(QJsonObject{{"query", query}}).toJson(QJsonDocument::Compact).toStdString(),
		{{"Client-Id", kGqlClientId}}, 10000);
	if (!res.ok())
		return {};
	QJsonValue v = QJsonDocument::fromJson(QByteArray::fromStdString(res.body)).object().value("data");
	for (const QString &key : path)
		v = v.toObject().value(key);
	return v.toArray();
}

// Las insignias de Twitch cambian poco: se piden una vez cada 6 horas para todos los canales.
BadgeSet globalBadges()
{
	std::lock_guard<std::mutex> lock(globalBadgesMutex);
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	if (globalBadgesCache.isEmpty() || now - globalBadgesAt > 6 * 3600 * 1000) {
		const BadgeSet fresh = parseBadgeSet(gqlBadges(
			QStringLiteral("query{badges{setID version title imageURL(size:QUADRUPLE)}}"), {"badges"}));
		if (!fresh.isEmpty() || globalBadgesCache.isEmpty()) {
			globalBadgesCache = fresh;
			// Si falló, se reintenta en 10 minutos.
			globalBadgesAt = fresh.isEmpty() ? now - 6 * 3600 * 1000 + 10 * 60 * 1000 : now;
		}
	}
	return globalBadgesCache;
}

// Las insignias propias del canal y, de paso, su id de usuario (para los emotes de 7TV, BTTV y FFZ).
BadgeSet channelBadges(const QString &login, QString &userId)
{
	const net::Response res = net::postJson(
		"https://gql.twitch.tv/gql",
		QJsonDocument(QJsonObject{{"query",
					   QStringLiteral("query{user(login:\"%1\"){id broadcastBadges{setID version title "
							  "imageURL(size:QUADRUPLE)}}}")
						   .arg(login)}})
			.toJson(QJsonDocument::Compact)
			.toStdString(),
		{{"Client-Id", kGqlClientId}}, 10000);
	if (!res.ok())
		return {};
	const QJsonObject user =
		QJsonDocument::fromJson(QByteArray::fromStdString(res.body)).object().value("data").toObject().value("user").toObject();
	userId = user.value("id").toString();
	return parseBadgeSet(user.value("broadcastBadges").toArray());
}

// Quita los primeros `count` caracteres de texto (no toca emotes; para si llega a uno).
QJsonArray dropLeadingText(const QJsonArray &parts, qsizetype count)
{
	QJsonArray out;
	for (const QJsonValue v : parts) {
		QJsonObject p = v.toObject();
		if (count > 0) {
			if (p.value("type").toString() != "text") {
				count = 0;
			} else {
				const QString text = p.value("text").toString();
				if (text.size() <= count) {
					count -= text.size();
					continue;
				}
				p.insert("text", text.mid(count));
				count = 0;
			}
		}
		out.append(p);
	}
	return out;
}

// Los GIF de GIPHY que Twitch deja mandar en el chat. En el texto llega "[Título GIF by autor]" y en
// la etiqueta gifs, "inicio-fin|id|dirección" (posiciones en caracteres Unicode, como los emotes).
// Cada uno pasa a ser un emote marcado con gif, que la fuente dibuja grande.
QJsonArray applyGifs(const QJsonArray &parts, const QString &body, const QString &tag)
{
	if (tag.isEmpty())
		return parts;
	const QList<uint> points = body.toUcs4();
	QJsonArray out = parts;
	for (const QString &entry : tag.split(',', Qt::SkipEmptyParts)) {
		const QStringList fields = entry.split('|');
		if (fields.size() < 3)
			continue;
		const QUrl url(fields.at(2));
		const QString host = url.host();
		if (url.scheme() != QLatin1String("https") ||
		    !(host == QLatin1String("giphy.com") || host.endsWith(QLatin1String(".giphy.com"))))
			continue;
		const QStringList range = fields.at(0).split('-');
		bool okStart = false, okEnd = false;
		const qsizetype start = range.value(0).toLongLong(&okStart), end = range.value(1).toLongLong(&okEnd);
		if (!okStart || !okEnd || start < 0 || end < start || end >= points.size())
			continue;
		const QString label = QString::fromUcs4(reinterpret_cast<const char32_t *>(points.constData()) + start,
							end - start + 1);
		QJsonArray next;
		bool placed = false;
		for (const QJsonValue v : out) {
			const QJsonObject p = v.toObject();
			const QString text = p.value("text").toString();
			const qsizetype at = placed || p.value("type").toString() != "text" ? -1 : text.indexOf(label);
			if (at < 0) {
				next.append(p);
				continue;
			}
			placed = true;
			if (!text.left(at).trimmed().isEmpty())
				next.append(textPart(text.left(at)));
			QJsonObject gif = emotePart(url.toString(), label);
			gif.insert("gif", true);
			next.append(gif);
			if (!text.mid(at + label.size()).trimmed().isEmpty())
				next.append(textPart(text.mid(at + label.size())));
		}
		out = next;
	}
	return out;
}

} // namespace

BadgeSet parseBadgeSet(const QJsonArray &badges)
{
	BadgeSet out;
	for (const QJsonValue v : badges) {
		const QJsonObject b = v.toObject();
		const QString set = b.value("setID").toString(), version = b.value("version").toString();
		const QString url = b.value("imageURL").toString();
		if (set.isEmpty() || !url.startsWith(QLatin1String("https://")))
			continue;
		out.insert(set + '/' + version, QJsonObject{{"url", url}, {"title", b.value("title").toString()}});
	}
	return out;
}

QJsonArray badgeImages(const QString &tag, const BadgeSet &channel, const BadgeSet &global)
{
	QJsonArray out;
	for (const QString &b : tag.split(',', Qt::SkipEmptyParts)) {
		auto it = channel.constFind(b);
		if (it == channel.constEnd()) {
			it = global.constFind(b);
			if (it == global.constEnd())
				continue;
		}
		const QJsonObject image = badgeImage(it->value("url").toString(), it->value("title").toString(),
						     roleOf(b.section('/', 0, 0)));
		if (!image.isEmpty())
			out.append(image);
	}
	return out;
}

QString announcementColor(const QString &name)
{
	// El primer color del degradado con que Twitch pinta cada anuncio.
	if (name == "BLUE")
		return "#00d6d6";
	if (name == "GREEN")
		return "#00db84";
	if (name == "ORANGE")
		return "#ffb31a";
	if (name == "PURPLE")
		return "#9146ff";
	return "#9146ff"; // PRIMARY: el color del canal, que IRC no dice
}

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

QJsonObject toMessage(const IrcMessage &msg, const QString &channel, const BadgeSet *channelBadges,
		      const BadgeSet *globalBadges)
{
	QString author = msg.tags.value("display-name");
	if (author.isEmpty())
		author = msg.prefix.section('!', 0, 0);

	MessageOptions o;
	o.color = msg.tags.value("color");
	o.badges = badges(msg.tags.value("badges"));
	o.id = msg.tags.value("id");
	o.authorId = msg.tags.value("user-id");
	if (channelBadges || globalBadges)
		o.badgeImages = badgeImages(msg.tags.value("badges"), channelBadges ? *channelBadges : BadgeSet(),
					    globalBadges ? *globalBadges : BadgeSet());

	if (msg.command == "PRIVMSG") {
		QString body = msg.params.isEmpty() ? QString() : msg.params.last();
		o.first = msg.tags.value("first-msg") == "1";
		o.replyAuthor = msg.tags.value("reply-parent-display-name");
		if (o.replyAuthor.isEmpty())
			o.replyAuthor = msg.tags.value("reply-parent-user-login");
		if (!o.replyAuthor.isEmpty())
			o.replyText = msg.tags.value("reply-parent-msg-body");
		if (body.startsWith("\x01"
				    "ACTION ") &&
		    body.endsWith('\x01')) {
			body = body.mid(8, body.size() - 9);
			o.action = true;
		}
		const QString bits = msg.tags.value("bits");
		if (!bits.isEmpty()) {
			o.kind = "highlight";
			o.amount = bits + " bits";
		}
		QJsonArray parts = applyGifs(splitEmotes(body, msg.tags.value("emotes")), body, msg.tags.value("gifs"));
		// Twitch empieza la respuesta con "@autor ": ya se ve en la línea de la respuesta.
		if (!o.replyAuthor.isEmpty()) {
			for (const QString &name : {o.replyAuthor, msg.tags.value("reply-parent-user-login")}) {
				const QString mention = '@' + name + ' ';
				if (!name.isEmpty() && body.startsWith(mention, Qt::CaseInsensitive)) {
					parts = dropLeadingText(parts, mention.size());
					break;
				}
			}
		}
		return makeMessage("twitch", channel, author, parts, o);
	}
	if (msg.command == "USERNOTICE") {
		const QString body = msg.params.size() > 1 ? msg.params.last() : QString();
		o.kind = "highlight";
		o.system = msg.tags.value("system-msg");
		if (msg.tags.value("msg-id") == "announcement")
			o.accent = announcementColor(msg.tags.value("msg-param-color"));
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

QHash<QString, QString> avatarsFromGql(const QJsonObject &response)
{
	QHash<QString, QString> out;
	for (const QJsonValue v : response.value("data").toObject().value("users").toArray()) {
		const QJsonObject user = v.toObject();
		const QString id = user.value("id").toString(), url = user.value("profileImageURL").toString();
		if (!id.isEmpty() && url.startsWith(QLatin1String("https://")))
			out.insert(id, url);
	}
	return out;
}

QHash<QString, QString> fetchAvatars(const QStringList &userIds, bool *ok)
{
	QJsonArray ids;
	for (const QString &id : userIds) {
		bool number = false;
		id.toULongLong(&number); // los id de Twitch son números: nada más entra en la consulta
		if (number && ids.size() < 100)
			ids.append(id);
	}
	if (ok)
		*ok = true;
	if (ids.isEmpty())
		return {};
	const QJsonObject query{{"query", QStringLiteral("query($ids:[ID!]){users(ids:$ids){id profileImageURL(width:70)}}")},
				{"variables", QJsonObject{{"ids", ids}}}};
	net::Response res = net::postJson("https://gql.twitch.tv/gql",
					  QJsonDocument(query).toJson(QJsonDocument::Compact).toStdString(),
					  {{"Client-Id", kGqlClientId}});
	if (!res.ok()) {
		if (ok)
			*ok = false;
		return {};
	}
	return avatarsFromGql(QJsonDocument::fromJson(QByteArray::fromStdString(res.body)).object());
}

QStringList roomModes(const QHash<QString, QString> &tags)
{
	QStringList modes;
	if (tags.value("subs-only") == "1")
		modes << "subs";
	if (tags.value("emote-only") == "1")
		modes << "emotes";
	const int followers = tags.value("followers-only", "-1").toInt();
	if (followers >= 0)
		modes << QStringLiteral("followers:%1").arg(followers);
	const int slow = tags.value("slow").toInt();
	if (slow > 0)
		modes << QStringLiteral("slow:%1").arg(slow);
	return modes;
}

class TwitchConnector : public Connector {
public:
	using Connector::Connector;

protected:
	void session() override
	{
		const QString chan = source_.channel.toLower();
		auto ws = openSocket(kIrcUrl);
		ws->send("CAP REQ :twitch.tv/tags twitch.tv/commands");
		ws->send("PASS SCHMOOPIIE");
		ws->send("NICK justinfan" + std::to_string(QRandomGenerator::global()->bounded(10000, 99999)));
		ws->send("JOIN #" + chan.toStdString());
		// Las imágenes de las insignias: las de Twitch y las propias del canal (suscripción, bits).
		const BadgeSet global = globalBadges();
		QString userId;
		const BadgeSet own = channelBadges(chan, userId);
		// Emotes de 7TV, BetterTTV y FrankerFaceZ: los globales y los del canal (mandan los del canal).
		emotes::Map extra;
		if (emotes::enabled()) {
			extra = emotes::global();
			const emotes::Map mine = emotes::twitchChannel(userId);
			for (auto it = mine.constBegin(); it != mine.constEnd(); ++it)
				extra.insert(it.key(), it.value());
		}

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
					report_("connected", Text());
					if (msg.command == "ROOMSTATE") {
						// Twitch manda solo lo que cambió: se guarda el estado completo.
						for (auto it = msg.tags.constBegin(); it != msg.tags.constEnd(); ++it)
							roomState_.insert(it.key(), it.value());
						post_(roomStateEvent("twitch", roomModes(roomState_)));
					}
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
					QJsonObject m = toMessage(msg, chan, &own, &global);
					if (!m.isEmpty()) {
						if (!extra.isEmpty() && emotes::enabled())
							m.insert("parts", emotes::apply(m.value("parts").toArray(), extra));
						post_(m);
					}
				}
			}
		}
	}

private:
	QHash<QString, QString> roomState_;
};

std::shared_ptr<Connector> create(const SourceInfo &s, Connector::PostFn post, Connector::ReportFn report)
{
	return std::make_shared<TwitchConnector>(s, std::move(post), std::move(report));
}

} // namespace twitch
} // namespace chat
