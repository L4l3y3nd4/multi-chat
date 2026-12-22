// Kick: WebSocket público de Pusher.

#include "platforms.hpp"
#include "message.hpp"
#include "emotes.hpp"

#include <QJsonDocument>
#include <QRegularExpression>
#include <QUuid>

#include <algorithm>

namespace chat {
namespace kick {

namespace {

// Kick cambia la clave de Pusher sin avisar: se pide a su API y esta queda de reserva.
const char *const kFallbackKey = "34bf7a0ff419a2a775b9";
const char *const kFallbackCluster = "us2";

QString pusherUrl(const QString &key, const QString &cluster)
{
	return QStringLiteral("wss://ws-%1.pusher.com/app/%2?protocol=7&client=js&version=8.4.0&flash=false")
		.arg(cluster, key);
}

// Pregunta a Kick qué clave de Pusher usa ahora (lo mismo que hace su web).
QString resolvePusherUrl()
{
	const QJsonObject body{
		{"client", QJsonObject{{"id", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"type", "web"}}},
		{"capabilities",
		 QJsonObject{{"accepted_providers", QJsonArray{QJsonObject{{"provider", "pusher"}}}}}},
	};
	net::Response res = net::postJson("https://web.kick.com/api/v1/realtime/connection",
					  QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(),
					  {{"Accept", "application/json"}});
	if (res.ok()) {
		const QJsonObject data =
			QJsonDocument::fromJson(QByteArray::fromStdString(res.body)).object().value("data").toObject();
		for (const QJsonValue c : data.value("connections").toArray()) {
			const QJsonObject conn = c.toObject();
			const QJsonObject cred = conn.value("credentials").toObject();
			const QString key = cred.value("app_key").toString();
			const QString cluster = cred.value("cluster").toString();
			if (conn.value("provider").toString() == "pusher" && !key.isEmpty() && !cluster.isEmpty())
				return pusherUrl(key, cluster);
		}
	}
	return pusherUrl(kFallbackKey, kFallbackCluster);
}

QString emoteUrl(const QString &id)
{
	return QStringLiteral("https://files.kick.com/emotes/%1/fullsize").arg(id);
}

// Kick sends ids as strings or numbers.
QString idText(const QJsonValue &id)
{
	return id.isString() ? id.toString() : (id.isDouble() ? QString::number(id.toInteger()) : QString());
}

QJsonObject eventData(const QJsonObject &evt)
{
	const QJsonValue data = evt.value("data");
	return data.isString() ? QJsonDocument::fromJson(data.toString().toUtf8()).object() : data.toObject();
}

// Datos del canal (id del chatroom y si está en vivo). Kick a veces bloquea esta API.
// `failed`: no answer said the channel is missing and at least one request failed.
QJsonObject channelInfo(const QString &slug, QString &error, bool *failed = nullptr)
{
	bool sawFailure = false, sawMissing = false;
	if (failed)
		*failed = false;
	for (const char *version : {"v2", "v1"}) {
		net::Response res = net::get(QStringLiteral("https://kick.com/api/%1/channels/%2")
						     .arg(QString::fromLatin1(version), slug)
						     .toStdString(),
					     {{"Accept", "application/json"}});
		if (res.ok()) {
			QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(res.body));
			if (doc.isObject())
				return doc.object();
		}
		error = res.status ? QStringLiteral("HTTP %1").arg(res.status) : QString::fromStdString(res.error);
		(isLookupFailure(res.status) ? sawFailure : sawMissing) = true;
	}
	if (failed)
		*failed = sawFailure && !sawMissing;
	return {};
}

} // namespace

QJsonArray splitContent(const QString &content)
{
	static const QRegularExpression re(QStringLiteral("\\[emote:(\\d+):([^\\]]*)\\]"));
	QJsonArray parts;
	qsizetype cur = 0;
	auto it = re.globalMatch(content);
	while (it.hasNext()) {
		auto m = it.next();
		if (m.capturedStart() > cur)
			parts.append(textPart(content.mid(cur, m.capturedStart() - cur)));
		parts.append(emotePart(emoteUrl(m.captured(1)), m.captured(2)));
		cur = m.capturedEnd();
	}
	if (cur < content.size())
		parts.append(textPart(content.mid(cur)));
	return parts;
}

SubscriberBadges parseSubscriberBadges(const QJsonArray &badges)
{
	SubscriberBadges out;
	for (const QJsonValue v : badges) {
		const QJsonObject b = v.toObject();
		const QString url = b.value("badge_image").toObject().value("src").toString();
		if (url.startsWith(QLatin1String("https://")))
			out.append({b.value("months").toInt(), url});
	}
	std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
	return out;
}

// El slug de quien escribe, para buscar su foto de perfil: el del evento o el que Kick arma con
// el nombre (minúsculas y "_" como "-").
QString slugOf(const QJsonObject &sender)
{
	const QString slug = sender.value("slug").toString();
	return slug.isEmpty() ? sender.value("username").toString().toLower().replace('_', '-') : slug;
}

QJsonObject toMessage(const QJsonObject &data, const QString &channel, const SubscriberBadges &subscriberBadges)
{
	const QJsonObject sender = data.value("sender").toObject();
	const QJsonObject identity = sender.value("identity").toObject();
	MessageOptions o;
	o.color = identity.value("color").toString();
	for (const QJsonValue b : identity.value("badges").toArray()) {
		const QJsonObject badge = b.toObject();
		const QString type = badge.value("type").toString();
		// La insignia de suscriptor del canal según los meses (la más alta alcanzada).
		if (type == "subscriber" && !subscriberBadges.isEmpty()) {
			const int months = badge.value("count").toInt(1);
			QString url;
			for (const auto &[need, picture] : subscriberBadges)
				if (need <= months)
					url = picture;
			if (url.isEmpty())
				url = subscriberBadges.first().second;
			const QJsonObject image = badgeImage(url, badge.value("text").toString("Subscriber"), "subscriber");
			if (!image.isEmpty())
				o.badgeImages.append(image);
		}
		QString name;
		if (type == "broadcaster")
			name = "owner";
		else if (type == "moderator" || type == "vip" || type == "subscriber" || type == "verified" ||
			 type == "staff")
			name = type;
		else if (type == "og")
			name = "vip";
		else if (type == "founder")
			name = "subscriber";
		if (!name.isEmpty() && !o.badges.contains(name))
			o.badges << name;
	}
	// Las insignias con imagen de Kick: nivel, eventos, regalador de Kicks…
	for (const QJsonValue v : identity.value("badges_v2").toArray()) {
		const QJsonObject b = v.toObject();
		const QString name = b.value("name").toString();
		const int level = b.value("metadata").toObject().value("level").toInt();
		const QJsonObject image =
			badgeImage(b.value("image_url").toString(), level > 0 ? QStringLiteral("%1 %2").arg(name).arg(level) : name);
		if (!image.isEmpty())
			o.badgeImages.append(image);
	}
	o.id = idText(data.value("id"));
	o.authorId = idText(sender.value("id"));
	o.login = slugOf(sender);
	if (data.value("type").toString() == "reply") {
		const QJsonObject meta = data.value("metadata").toObject();
		o.replyAuthor = meta.value("original_sender").toObject().value("username").toString();
		// El texto original puede traer emotes como [emote:id:nombre]: se dejan sus nombres.
		static const QRegularExpression emote(QStringLiteral("\\[emote:\\d+:([^\\]]*)\\]"));
		o.replyText = meta.value("original_message").toObject().value("content").toString();
		o.replyText.replace(emote, QStringLiteral("\\1"));
	}
	return makeMessage("kick", channel, sender.value("username").toString("?"),
			   splitContent(data.value("content").toString()), o);
}

QJsonObject toEventMessage(const QString &event, const QJsonObject &data, const QString &channel)
{
	MessageOptions o;
	o.kind = "highlight";
	QString author;
	QJsonArray parts;
	if (event == "RewardRedeemedEvent") {
		author = data.value("username").toString();
		const QString title = data.value("reward_title").toString();
		o.systemText = title.isEmpty() ? Text{"Event.RewardUnnamed", {author, QString()}}
					       : Text{"Event.Reward", {author, QString(), title}};
		o.accent = data.value("reward_background_color").toString();
		o.authorId = idText(data.value("user_id"));
		const QString input = data.value("user_input").toString();
		if (!input.isEmpty())
			parts = splitContent(input);
	} else if (event == "KicksGifted") {
		const QJsonObject sender = data.value("sender").toObject();
		const QJsonObject gift = data.value("gift").toObject();
		author = sender.value("username").toString();
		o.color = sender.value("username_color").toString();
		o.authorId = idText(sender.value("id"));
		o.login = slugOf(sender);
		o.id = data.value("gift_transaction_id").toString();
		const int amount = gift.value("amount").toInt();
		if (amount > 0)
			o.amount = QStringLiteral("%1 KICKS").arg(amount);
		o.systemText = Text{"Event.KicksGift", {author, gift.value("name").toString()}};
		const QString message = data.value("message").toString();
		if (!message.isEmpty())
			parts = splitContent(message);
	} else if (event == "App\\Events\\SubscriptionEvent") {
		author = data.value("username").toString();
		const int months = data.value("months").toInt();
		o.systemText = months > 1 ? Text{"Event.SubMonths", {author, QString::number(months)}}
					  : Text{"Event.Sub", {author}};
	} else if (event == "App\\Events\\GiftedSubscriptionsEvent") {
		author = data.value("gifter_username").toString();
		const int count = data.value("gifted_usernames").toArray().size();
		o.systemText = count > 1 ? Text{"Event.GiftSubs", {author, QString::number(count)}}
					 : Text{"Event.GiftSub", {author}};
	} else if (event == "App\\Events\\StreamHostEvent") {
		author = data.value("host_username").toString();
		const int viewers = data.value("number_viewers").toInt();
		o.systemText = viewers == 1 ? Text{"Event.RaidOne", {author}}
					    : Text{"Event.Raid", {author, QString::number(viewers)}};
		const QString message = data.value("optional_message").toString();
		if (!message.isEmpty())
			parts = splitContent(message);
	} else {
		return {};
	}
	if (author.isEmpty())
		author = QStringLiteral("?");
	return makeMessage("kick", channel, author, parts, o);
}

QJsonObject toPrediction(const QJsonObject &data)
{
	const QJsonObject p = data.value("prediction").toObject();
	const QString id = p.value("id").toString();
	if (id.isEmpty())
		return {};
	const QString state = p.value("state").toString();
	if (state == "CANCELLED" || state == "CANCELED")
		return removeEvent("poll", "kick");
	double total = 0;
	const QJsonArray outcomes = p.value("outcomes").toArray();
	for (const QJsonValue v : outcomes)
		total += v.toObject().value("total_vote_amount").toDouble();
	QList<QPair<QString, double>> options;
	for (const QJsonValue v : outcomes) {
		const QJsonObject outcome = v.toObject();
		options.append({outcome.value("title").toString(),
				total > 0 ? 100.0 * outcome.value("total_vote_amount").toDouble() / total : 0.0});
	}
	return pollEvent("kick", id, p.value("title").toString(), "prediction", options, QString(), state != "ACTIVE");
}

QJsonObject toDeletion(const QString &event, const QJsonObject &data)
{
	if (event == "App\\Events\\MessageDeletedEvent") {
		// {"id": event id, "message": {"id": chat message id}}
		const QString id = idText(data.value("message").toObject().value("id"));
		return id.isEmpty() ? QJsonObject() : deleteMessage("kick", id);
	}
	if (event == "App\\Events\\UserBannedEvent") {
		// {"user": {"id", "username", "slug"}, "banned_by": {...}, "permanent", "duration"}: ban or timeout.
		const QJsonObject user = data.value("user").toObject();
		const QString userId = idText(user.value("id"));
		const QString username = user.value("username").toString();
		if (userId.isEmpty() && username.isEmpty())
			return {};
		return deleteAuthor("kick", userId, username);
	}
	if (event == "App\\Events\\ChatroomClearEvent")
		return clearChannel("kick");
	return {};
}

LiveResult checkLive(const QString &channel)
{
	LiveResult r;
	QString error;
	QJsonObject info = channelInfo(channel, error);
	if (!info.isEmpty()) {
		const QJsonValue stream = info.value("livestream");
		r.live = stream.isObject() ? 1 : 0;
		if (stream.isObject())
			r.viewers = stream.toObject().value("viewer_count").toInt(-1);
	}
	return r;
}

Profile profileFromChannel(const QJsonObject &channel)
{
	const QJsonObject user = channel.value("user").toObject();
	return {user.value("username").toString(), user.value("profile_pic").toString()};
}

Profile fetchProfile(const QString &channel)
{
	QString error;
	bool failed = false;
	Profile profile = profileFromChannel(channelInfo(channel, error, &failed));
	profile.failed = failed;
	return profile;
}

class KickConnector : public Connector {
public:
	using Connector::Connector;

protected:
	void session() override
	{
		if (chatroom_.isEmpty())
			chatroom_ = source_.extra;
		if (chatroom_.isEmpty()) {
			QString error;
			QJsonObject info = channelInfo(source_.channel, error);
			const QJsonValue id = info.value("chatroom").toObject().value("id");
			if (id.isDouble())
				chatroom_ = QString::number(id.toInteger());
			if (chatroom_.isEmpty())
				throw ChatError(error.isEmpty() ? Text{"Error.KickNoChat", {source_.channel}}
								: Text{"Error.KickChannel", {error, source_.channel}});
		}

		// El id del canal (para los Kicks y las predicciones) y las insignias de suscriptor. Si Kick
		// bloquea la consulta, el chat funciona igual, sin eso.
		if (channelId_.isEmpty()) {
			QString error;
			const QJsonObject info = channelInfo(source_.channel, error);
			const QJsonValue id = info.value("id");
			if (id.isDouble())
				channelId_ = QString::number(id.toInteger());
			subscriberBadges_ = parseSubscriberBadges(info.value("subscriber_badges").toArray());
			const QJsonValue user = info.value("user_id");
			if (user.isDouble())
				userId_ = QString::number(user.toInteger());
		}
		// Emotes de 7TV (en Kick no hay BTTV ni FFZ): los globales y los del canal.
		emotes::Map extra;
		if (emotes::enabled()) {
			extra = emotes::global7tv();
			const emotes::Map mine = emotes::kickChannel(userId_);
			for (auto it = mine.constBegin(); it != mine.constEnd(); ++it)
				extra.insert(it.key(), it.value());
		}

		if (url_.isEmpty())
			url_ = resolvePusherUrl();
		auto ws = openSocket(url_.toStdString(), {{"Origin", "https://kick.com"}});
		// chatrooms.<id>.v2: mensajes, moderación, fijados y suscripciones · chatroom_<id>: canjes de
		// recompensas · channel_<id>: Kicks · predictions-channel-<id>: predicciones.
		QStringList channels{"chatrooms." + chatroom_ + ".v2", "chatroom_" + chatroom_};
		if (!channelId_.isEmpty())
			channels << "channel_" + channelId_ << "predictions-channel-" + channelId_;
		for (const QString &channel : channels) {
			const QJsonObject subscribe{{"event", "pusher:subscribe"},
						    {"data", QJsonObject{{"auth", ""}, {"channel", channel}}}};
			ws->send(QJsonDocument(subscribe).toJson(QJsonDocument::Compact).toStdString());
		}

		std::string raw;
		while (!stopped()) {
			if (ws->receive(raw) == net::WebSocket::Result::Closed) {
				if (stopped())
					return;
				url_.clear();
				throw ChatError(Text{"Error.Closed", {"Kick"}});
			}
			const QJsonObject evt = QJsonDocument::fromJson(QByteArray::fromStdString(raw)).object();
			const QString name = evt.value("event").toString();
			if (name == "pusher:ping") {
				ws->send(R"({"event":"pusher:pong","data":{}})");
			} else if (name == "pusher_internal:subscription_succeeded") {
				if (evt.value("channel").toString().endsWith(".v2"))
					report_("connected", Text());
			} else if (name == "pusher:error") {
				url_.clear(); // quizá cambió la clave: se vuelve a pedir al reconectar
				QJsonValue data = evt.value("data");
				const QJsonObject err = data.isString()
								? QJsonDocument::fromJson(data.toString().toUtf8()).object()
								: data.toObject();
				throw ChatError(Text{"Error.Pusher", {QString::number(err.value("code").toInt()),
								      err.value("message").toString()}});
			} else if (name == "App\\Events\\ChatMessageEvent") {
				QJsonObject m = toMessage(eventData(evt), source_.channel, subscriberBadges_);
				if (!extra.isEmpty() && emotes::enabled())
					m.insert("parts", emotes::apply(m.value("parts").toArray(), extra));
				post_(m);
			} else if (name == "App\\Events\\PinnedMessageCreatedEvent") {
				const QJsonObject pinned =
					toMessage(eventData(evt).value("message").toObject(), source_.channel, subscriberBadges_);
				if (!pinned.value("parts").toArray().isEmpty())
					post_(pinnedEvent("kick", pinned));
			} else if (name == "App\\Events\\PinnedMessageDeletedEvent") {
				post_(removeEvent("pinned", "kick"));
			} else if (name == "PredictionUpdated") {
				const QJsonObject poll = toPrediction(eventData(evt));
				if (!poll.isEmpty())
					post_(poll);
			} else if (QJsonObject m = toEventMessage(name, eventData(evt), source_.channel); !m.isEmpty()) {
				post_(m);
			} else {
				QJsonObject deletion = toDeletion(name, eventData(evt));
				if (!deletion.isEmpty())
					post_(deletion);
			}
		}
	}

private:
	QString chatroom_; // se conserva entre reconexiones
	QString channelId_;
	QString userId_;
	SubscriberBadges subscriberBadges_;
	QString url_;      // ídem, salvo si Pusher la rechaza
};

std::shared_ptr<Connector> create(const SourceInfo &s, Connector::PostFn post, Connector::ReportFn report)
{
	return std::make_shared<KickConnector>(s, std::move(post), std::move(report));
}

} // namespace kick
} // namespace chat
