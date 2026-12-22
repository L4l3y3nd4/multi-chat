#include "emotes.hpp"
#include "message.hpp"

#include "../net/net.hpp"

#include <QDateTime>
#include <QJsonDocument>
#include <QRegularExpression>

#include <atomic>
#include <mutex>

namespace chat {
namespace emotes {

namespace {

constexpr int kMaxEmotes = 6000;      // per map: a channel can have a couple of thousand
constexpr qint64 kGlobalTtlMs = 6 * 3600 * 1000;
constexpr qint64 kRetryMs = 10 * 60 * 1000;

std::atomic<bool> on{true};

bool validCode(const QString &code)
{
	return !code.isEmpty() && code.size() <= 60 && !code.contains(QLatin1Char(' '));
}

QJsonDocument fetch(const QString &url)
{
	const net::Response res = net::get(url.toStdString(), {{"Accept", "application/json"}}, 10000);
	return res.ok() ? QJsonDocument::fromJson(QByteArray::fromStdString(res.body)) : QJsonDocument();
}

void merge(Map &into, const Map &from)
{
	for (auto it = from.constBegin(); it != from.constEnd() && into.size() < kMaxEmotes; ++it)
		into.insert(it.key(), it.value());
}

struct Cache {
	std::mutex mutex;
	Map all, sevenTv;
	qint64 nextFetch = 0;
};

Cache &cache()
{
	static Cache c;
	return c;
}

void refreshGlobals()
{
	Cache &c = cache();
	std::lock_guard<std::mutex> lock(c.mutex);
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	if (now < c.nextFetch)
		return;
	const Map sevenTv = parse7tv(fetch(QStringLiteral("https://7tv.io/v3/emote-sets/global")).object());
	Map all = parseFfz(fetch(QStringLiteral("https://api.frankerfacez.com/v1/set/global")).object());
	merge(all, parseBttv(fetch(QStringLiteral("https://api.betterttv.net/3/cached/emotes/global")).array()));
	merge(all, sevenTv);
	// Si no llegó nada (sin red), se conserva lo anterior y se reintenta pronto.
	if (!all.isEmpty()) {
		c.all = all;
		c.sevenTv = sevenTv;
	}
	c.nextFetch = now + (all.isEmpty() ? kRetryMs : kGlobalTtlMs);
}

} // namespace

void setEnabled(bool enabled)
{
	on = enabled;
}

bool enabled()
{
	return on;
}

Map parse7tv(const QJsonObject &setOrUser)
{
	static const QRegularExpression validId(QStringLiteral("^[0-9A-Za-z]{8,40}$"));
	Map out;
	const QJsonObject set = setOrUser.contains("emote_set") ? setOrUser.value("emote_set").toObject() : setOrUser;
	for (const QJsonValue v : set.value("emotes").toArray()) {
		if (out.size() >= kMaxEmotes)
			break;
		const QJsonObject e = v.toObject();
		const QString id = e.value("id").toString(), name = e.value("name").toString();
		if (validCode(name) && validId.match(id).hasMatch())
			out.insert(name, QStringLiteral("https://cdn.7tv.app/emote/%1/2x.webp").arg(id));
	}
	return out;
}

Map parseBttv(const QJsonValue &listOrChannel)
{
	static const QRegularExpression validId(QStringLiteral("^[0-9a-f]{24}$"));
	Map out;
	const auto add = [&out](const QJsonArray &list) {
		for (const QJsonValue v : list) {
			if (out.size() >= kMaxEmotes)
				break;
			const QJsonObject e = v.toObject();
			const QString id = e.value("id").toString(), code = e.value("code").toString();
			if (validCode(code) && validId.match(id).hasMatch())
				out.insert(code, QStringLiteral("https://cdn.betterttv.net/emote/%1/2x").arg(id));
		}
	};
	if (listOrChannel.isArray()) {
		add(listOrChannel.toArray());
	} else {
		add(listOrChannel.toObject().value("channelEmotes").toArray());
		add(listOrChannel.toObject().value("sharedEmotes").toArray());
	}
	return out;
}

Map parseFfz(const QJsonObject &response)
{
	Map out;
	QStringList wanted;
	for (const QJsonValue v : response.value("default_sets").toArray())
		wanted << QString::number(v.toInteger());
	const QJsonObject sets = response.value("sets").toObject();
	for (auto it = sets.constBegin(); it != sets.constEnd(); ++it) {
		if (response.contains("default_sets") && !wanted.contains(it.key()))
			continue;
		for (const QJsonValue v : it.value().toObject().value("emoticons").toArray()) {
			if (out.size() >= kMaxEmotes)
				break;
			const QJsonObject e = v.toObject();
			const QJsonObject urls = e.value("urls").toObject();
			QString url = urls.value("2").toString();
			if (url.isEmpty())
				url = urls.value("1").toString();
			if (url.startsWith(QLatin1String("//")))
				url.prepend(QLatin1String("https:"));
			const QString name = e.value("name").toString();
			if (validCode(name) && url.startsWith(QLatin1String("https://cdn.frankerfacez.com/")))
				out.insert(name, url);
		}
	}
	return out;
}

QJsonArray apply(const QJsonArray &parts, const Map &emotes)
{
	if (emotes.isEmpty())
		return parts;
	QJsonArray out;
	for (const QJsonValue v : parts) {
		const QJsonObject part = v.toObject();
		if (part.value("type").toString() != QLatin1String("text")) {
			out.append(part);
			continue;
		}
		// Palabra a palabra: el texto entre emotes se junta de nuevo, con sus espacios.
		const QString text = part.value("text").toString();
		QString pending;
		qsizetype i = 0;
		while (i < text.size()) {
			qsizetype end = i;
			const bool space = text[i].isSpace();
			while (end < text.size() && text[end].isSpace() == space)
				++end;
			const QString word = text.mid(i, end - i);
			const auto found = space ? emotes.constEnd() : emotes.constFind(word);
			if (found == emotes.constEnd()) {
				pending += word;
			} else {
				if (!pending.isEmpty())
					out.append(textPart(pending));
				pending.clear();
				out.append(emotePart(*found, word));
			}
			i = end;
		}
		if (!pending.isEmpty())
			out.append(textPart(pending));
	}
	return out;
}

Map global()
{
	refreshGlobals();
	std::lock_guard<std::mutex> lock(cache().mutex);
	return cache().all;
}

Map global7tv()
{
	refreshGlobals();
	std::lock_guard<std::mutex> lock(cache().mutex);
	return cache().sevenTv;
}

Map twitchChannel(const QString &id)
{
	static const QRegularExpression digits(QStringLiteral("^\\d{1,20}$"));
	Map out;
	if (!digits.match(id).hasMatch())
		return out;
	merge(out, parseFfz(fetch(QStringLiteral("https://api.frankerfacez.com/v1/room/id/%1").arg(id)).object()));
	merge(out, parseBttv(fetch(QStringLiteral("https://api.betterttv.net/3/cached/users/twitch/%1").arg(id)).object()));
	merge(out, parse7tv(fetch(QStringLiteral("https://7tv.io/v3/users/twitch/%1").arg(id)).object()));
	return out;
}

Map kickChannel(const QString &id)
{
	static const QRegularExpression digits(QStringLiteral("^\\d{1,20}$"));
	if (!digits.match(id).hasMatch())
		return {};
	return parse7tv(fetch(QStringLiteral("https://7tv.io/v3/users/kick/%1").arg(id)).object());
}

} // namespace emotes
} // namespace chat
