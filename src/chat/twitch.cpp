// Twitch: IRC sobre WebSocket, anónimo y de solo lectura (chat, bits, suscripciones, regalos, raids).
// Con un token OAuth del streamer, además EventSub para seguidores y canjes de puntos, que el IRC
// anónimo no recibe.

#include "platforms.hpp"
#include "message.hpp"
#include "emotes.hpp"
#include <QUrl>

#include <QDateTime>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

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
		} else if (msgId == "giftpaidupgrade" || msgId == "anongiftpaidupgrade") {
			const QString sender = msg.tags.value("msg-param-sender-name");
			o.systemText = sender.isEmpty() || msgId == "anongiftpaidupgrade"
					       ? Text{"Event.GiftUpgradeAnon", {author}}
					       : Text{"Event.GiftUpgrade", {author, sender}};
		} else if (msgId == "primepaidupgrade") {
			o.systemText = Text{"Event.PrimeUpgrade", {author}};
		} else if (msgId == "standardpayforward" || msgId == "communitypayforward") {
			const QString prior = msg.tags.value("msg-param-prior-gifter-display-name");
			o.systemText = msgId == "communitypayforward" || prior.isEmpty()
					       ? Text{"Event.PayForwardCommunity", {author}}
					       : Text{"Event.PayForward", {author, prior}};
		} else if (msgId == "bitsbadgetier" && !msg.tags.value("msg-param-threshold").isEmpty()) {
			o.systemText = Text{"Event.BitsBadge", {author, msg.tags.value("msg-param-threshold")}};
		} else if (msgId == "viewermilestone" && msg.tags.value("msg-param-category") == "watch-streak" &&
			   !msg.tags.value("msg-param-value").isEmpty()) {
			o.systemText = Text{"Event.WatchStreak", {author, msg.tags.value("msg-param-value")}};
		} else if (msgId == "charitydonation") {
			bool ok = false;
			const double minor = msg.tags.value("msg-param-donation-amount").toDouble(&ok);
			const int exponent = msg.tags.value("msg-param-exponent").toInt();
			if (ok) {
				double value = minor;
				for (int i = 0; i < exponent; ++i)
					value /= 10.0;
				o.amount = QString::number(value, 'f', exponent > 0 ? exponent : 0) + " " +
					   msg.tags.value("msg-param-donation-currency");
			}
			o.systemText = Text{"Event.Charity", {author, msg.tags.value("msg-param-charity-name")}};
		} else if (msgId == "onetapgiftredeemed" || msgId == "onetapstreakstarted" ||
			   msgId == "onetapstreakexpired") {
			// Combos de bits: el texto de Twitch ya es claro; se marca como bits si dice cuántos.
			const QString bits = msg.tags.value("msg-param-bits-spent");
			if (!bits.isEmpty())
				o.amount = bits + " bits";
		}
		// Nivel de la suscripción (sub, resub, regalos): Prime, nivel 2 o nivel 3.
		const QString plan = msg.tags.value("msg-param-sub-plan");
		if (o.amount.isEmpty() && (msgId == "sub" || msgId == "resub" || msgId == "subgift" ||
					   msgId == "anonsubgift" || msgId == "submysterygift" || msgId == "anonsubmysterygift")) {
			if (plan == "Prime")
				o.amount = QStringLiteral("Prime");
			else if (plan == "2000")
				o.amount = QStringLiteral("Tier 2");
			else if (plan == "3000")
				o.amount = QStringLiteral("Tier 3");
		}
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

QJsonObject eventSubMessage(const QJsonObject &message, const QString &channel)
{
	const QJsonObject metadata = message.value("metadata").toObject();
	if (metadata.value("message_type").toString() != "notification")
		return {};
	const QJsonObject payload = message.value("payload").toObject();
	const QString type = payload.value("subscription").toObject().value("type").toString();
	const QJsonObject event = payload.value("event").toObject();
	if (type == "channel.hype_train.begin" || type == "channel.hype_train.end") {
		MessageOptions h;
		h.kind = "highlight";
		h.id = event.value("id").toString() + (type.endsWith("begin") ? "-begin" : "-end");
		const QString level = QString::number(std::max(1, event.value("level").toInt(1)));
		h.systemText = type.endsWith("begin") ? Text{"Event.HypeTrainStart", {level}}
						      : Text{"Event.HypeTrainEnd", {level}};
		const int total = event.value("total").toInt();
		if (total > 0)
			h.amount = QString::number(total) + " pts";
		QString name = event.value("broadcaster_user_name").toString();
		if (name.isEmpty())
			name = channel;
		return makeMessage("twitch", channel, name, QJsonArray(), h);
	}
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

RefreshResult refreshAccessToken(const QString &refreshToken, const QString &clientId, const QString &clientSecret)
{
	if (refreshToken.trimmed().isEmpty())
		return {};
	net::Response res;
	if (!clientId.trimmed().isEmpty() && !clientSecret.trimmed().isEmpty()) {
		const QByteArray form = "grant_type=refresh_token&refresh_token=" +
					QUrl::toPercentEncoding(refreshToken.trimmed()) +
					"&client_id=" + QUrl::toPercentEncoding(clientId.trimmed()) +
					"&client_secret=" + QUrl::toPercentEncoding(clientSecret.trimmed());
		res = net::request("POST", "https://id.twitch.tv/oauth2/token",
				   {{"Content-Type", "application/x-www-form-urlencoded"}}, form.toStdString());
	} else {
		const QJsonObject body{{"refresh_token", refreshToken.trimmed()}};
		res = net::postJson("https://twitchtokengenerator.com/api/v2/tokens/refresh",
				    QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString());
	}
	if (!res.ok())
		return {};
	return parseRefresh(QJsonDocument::fromJson(QByteArray::fromStdString(res.body)).object());
}

int parseDuration(const QString &text)
{
	static const QRegularExpression re(QStringLiteral("^(\\d+)\\s*([smhdw]?)$"),
					   QRegularExpression::CaseInsensitiveOption);
	const QRegularExpressionMatch m = re.match(text.trimmed());
	if (!m.hasMatch())
		return 0;
	qint64 n = m.captured(1).toLongLong();
	const QString unit = m.captured(2).toLower();
	if (unit == "m")
		n *= 60;
	else if (unit == "h")
		n *= 3600;
	else if (unit == "d")
		n *= 86400;
	else if (unit == "w")
		n *= 604800;
	return int(std::clamp<qint64>(n, 1, 1209600)); // Twitch: de 1 s a 2 semanas
}

Command parseCommand(const QString &input)
{
	Command c;
	const QString text = input.trimmed();
	if (text.isEmpty()) {
		c.kind = Command::Invalid;
		return c;
	}
	if (!text.startsWith('/')) {
		c.kind = Command::Chat;
		c.text = text;
		return c;
	}
	QStringList words = text.mid(1).split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
	const QString name = words.isEmpty() ? QString() : words.takeFirst().toLower();
	auto takeUser = [&words]() {
		QString user = words.isEmpty() ? QString() : words.takeFirst();
		if (user.startsWith('@'))
			user = user.mid(1);
		return user.toLower();
	};
	if (name == "ban") {
		c.kind = Command::Ban;
		c.user = takeUser();
		c.reason = words.join(' ');
	} else if (name == "unban" || name == "untimeout") {
		c.kind = Command::Unban;
		c.user = takeUser();
	} else if (name == "timeout" || name == "to") {
		c.kind = Command::Timeout;
		c.user = takeUser();
		c.seconds = 600;
		if (!words.isEmpty() && parseDuration(words.first()) > 0)
			c.seconds = parseDuration(words.takeFirst());
		c.reason = words.join(' ');
	} else {
		c.kind = Command::Invalid;
		c.error = Text{"Mod.UnknownCommand", {"/" + name}};
		return c;
	}
	if (c.user.isEmpty()) {
		c.kind = Command::Invalid;
		c.error = Text{"Mod.NeedUser", {"/" + name}};
	}
	return c;
}

QString requiredScope(Command::Kind kind)
{
	switch (kind) {
	case Command::Chat:
		return QStringLiteral("user:write:chat");
	case Command::Ban:
	case Command::Unban:
	case Command::Timeout:
		return QStringLiteral("moderator:manage:banned_users");
	case Command::Delete:
		return QStringLiteral("moderator:manage:chat_messages");
	case Command::Invalid:
		break;
	}
	return {};
}

namespace {
QJsonObject jsonOf(const net::Response &res)
{
	return QJsonDocument::fromJson(QByteArray::fromStdString(res.body)).object();
}

// Error de Helix como texto para la persona.
Text helixFailure(const net::Response &res, const QString &scope)
{
	const QString message = jsonOf(res).value("message").toString();
	if (res.status == 401 && message.contains("scope", Qt::CaseInsensitive))
		return Text{"Mod.MissingScope", {scope}};
	if (res.status == 403)
		return Text{"Mod.NotModerator", {}};
	if (res.status == 0)
		return Text{"Mod.Network", {}};
	return Text{"Mod.Failed", {message.isEmpty() ? QString::number(res.status) : message}};
}
} // namespace

ActionResult runAction(const ActionAuth &authIn, const QString &channel, const Command &cmd, const QString &userIdIn,
		       const QString &messageId)
{
	ActionResult out;
	if (cmd.kind == Command::Invalid) {
		out.message = cmd.error;
		return out;
	}
	QString bearer = authIn.token.trimmed();
	if (bearer.startsWith("oauth:", Qt::CaseInsensitive))
		bearer = bearer.mid(6);
	auto validate = [&bearer] {
		return net::get("https://id.twitch.tv/oauth2/validate",
				{{"Authorization", "OAuth " + bearer.toStdString()}});
	};
	net::Response res = validate();
	if (res.status == 401) {
		const RefreshResult r = refreshAccessToken(authIn.refreshToken, authIn.clientId, authIn.clientSecret);
		if (!r.accessToken.isEmpty()) {
			bearer = r.accessToken;
			out.newToken = r.accessToken;
			out.newRefreshToken = r.refreshToken;
			res = validate();
		}
	}
	if (res.status == 401) {
		out.message = Text{"Detail.TwitchTokenInvalid", {}};
		return out;
	}
	if (!res.ok()) {
		out.message = helixFailure(res, QString());
		return out;
	}
	const TokenInfo token = parseValidate(jsonOf(res));
	const QString scope = requiredScope(cmd.kind);
	if (!token.scopes.contains(scope)) {
		out.message = Text{"Mod.MissingScope", {scope}};
		return out;
	}
	const net::Headers headers{{"Client-Id", token.clientId.toStdString()},
				   {"Authorization", "Bearer " + bearer.toStdString()}};
	auto userId = [&headers](const QString &login) {
		net::Response r = net::get("https://api.twitch.tv/helix/users?login=" +
						   QUrl::toPercentEncoding(login.toLower()).toStdString(),
					   headers);
		return jsonOf(r).value("data").toArray().at(0).toObject().value("id").toString();
	};
	const QString broadcaster = userId(channel);
	if (broadcaster.isEmpty()) {
		out.message = Text{"Mod.UserNotFound", {channel}};
		return out;
	}
	const std::string base = "broadcaster_id=" + broadcaster.toStdString() +
				 "&moderator_id=" + token.userId.toStdString();

	if (cmd.kind == Command::Chat) {
		const QJsonObject body{{"broadcaster_id", broadcaster}, {"sender_id", token.userId}, {"message", cmd.text}};
		res = net::postJson("https://api.twitch.tv/helix/chat/messages",
				    QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), headers);
		if (!res.ok()) {
			out.message = helixFailure(res, scope);
			return out;
		}
		const QJsonObject sent = jsonOf(res).value("data").toArray().at(0).toObject();
		if (sent.contains("is_sent") && !sent.value("is_sent").toBool()) {
			const QString why = sent.value("drop_reason").toObject().value("message").toString();
			out.message = Text{"Mod.NotSent", {why}};
			return out;
		}
		out.ok = true;
		return out;
	}

	if (cmd.kind == Command::Delete) {
		res = net::request("DELETE", "https://api.twitch.tv/helix/moderation/chat?" + base + "&message_id=" +
						     QUrl::toPercentEncoding(messageId).toStdString(),
				   headers);
		out.ok = res.ok();
		out.message = out.ok ? Text{"Mod.Deleted", {}} : helixFailure(res, scope);
		return out;
	}

	QString target = userIdIn;
	if (target.isEmpty())
		target = userId(cmd.user);
	if (target.isEmpty()) {
		out.message = Text{"Mod.UserNotFound", {cmd.user}};
		return out;
	}
	if (cmd.kind == Command::Unban) {
		res = net::request("DELETE", "https://api.twitch.tv/helix/moderation/bans?" + base + "&user_id=" +
						     target.toStdString(),
				   headers);
		out.ok = res.ok();
		out.message = out.ok ? Text{"Mod.Unbanned", {cmd.user}} : helixFailure(res, scope);
		return out;
	}
	QJsonObject data{{"user_id", target}};
	if (cmd.kind == Command::Timeout)
		data.insert("duration", cmd.seconds);
	if (!cmd.reason.isEmpty())
		data.insert("reason", cmd.reason.left(500));
	res = net::postJson("https://api.twitch.tv/helix/moderation/bans?" + base,
			    QJsonDocument(QJsonObject{{"data", data}}).toJson(QJsonDocument::Compact).toStdString(),
			    headers);
	out.ok = res.ok();
	if (!out.ok)
		out.message = helixFailure(res, scope);
	else if (cmd.kind == Command::Timeout)
		out.message = Text{"Mod.TimedOut", {cmd.user, formatDuration(cmd.seconds)}};
	else
		out.message = Text{"Mod.Banned", {cmd.user}};
	return out;
}

QString formatDuration(int seconds)
{
	if (seconds % 86400 == 0)
		return QString::number(seconds / 86400) + " d";
	if (seconds % 3600 == 0)
		return QString::number(seconds / 3600) + " h";
	if (seconds % 60 == 0)
		return QString::number(seconds / 60) + " min";
	return QString::number(seconds) + " s";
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
		{
			std::lock_guard<std::mutex> lock(noteMutex_);
			ircConnected_ = false;
		}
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
					// Con EventSub activo, el canje con texto llega por ahí con el nombre de la recompensa.
					if (msg.command == "PRIVMSG" && rewardsByEventSub_ &&
					    !msg.tags.value("custom-reward-id").isEmpty())
						continue;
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
			const RefreshResult r = refreshAccessToken(refreshToken, src.clientId, src.clientSecret);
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
				bool optional = false; // sin el permiso no se avisa: es un extra
			};
			const Sub subs[] = {
				{"channel.follow", "2", "moderator:read:followers", false},
				{"channel.channel_points_custom_reward_redemption.add", "1", "channel:read:redemptions",
				 true},
				{"channel.channel_points_automatic_reward_redemption.add", "2",
				 "channel:read:redemptions", true},
				{"channel.hype_train.begin", "2", "channel:read:hype_train", true, true},
				{"channel.hype_train.end", "2", "channel:read:hype_train", true, true},
			};
			QStringList missing;
			bool rewards = false;
			for (const Sub &sub : subs) {
				if (!token_.scopes.contains(sub.scope) ||
				    (sub.needsBroadcaster && token_.userId != broadcasterId_)) {
					if (sub.optional)
						continue;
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
					if (QString(sub.type).contains("reward_redemption"))
						rewards = true;
				} else if (!sub.optional && !missing.contains(sub.scope)) {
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
	QHash<QString, QString> roomState_;
};

std::shared_ptr<Connector> create(const SourceInfo &s, Connector::PostFn post, Connector::ReportFn report)
{
	return std::make_shared<TwitchConnector>(s, std::move(post), std::move(report));
}

} // namespace twitch
} // namespace chat
