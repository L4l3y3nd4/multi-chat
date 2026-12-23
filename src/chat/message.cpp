#include "message.hpp"
#include "../platforms-registry.hpp"

#include <QDateTime>
#include <QRegularExpression>
#include <QUrl>
#include <QUuid>

#include <algorithm>

namespace chat {

QString fillArgs(const QString &pattern, const QStringList &args)
{
	QString out;
	out.reserve(pattern.size());
	for (qsizetype i = 0; i < pattern.size(); ++i) {
		const QChar c = pattern.at(i);
		if (c == QLatin1Char('%') && i + 1 < pattern.size() && pattern.at(i + 1).isDigit()) {
			qsizetype end = i + 1;
			int number = 0;
			while (end < pattern.size() && pattern.at(end).isDigit() && end - i <= 2)
				number = number * 10 + pattern.at(end++).digitValue();
			if (number >= 1 && number <= args.size()) {
				out += args.at(number - 1);
				i = end - 1;
				continue;
			}
		}
		out += c;
	}
	return out;
}

const QHash<QString, QString> &englishTexts()
{
	// Keep in sync with data/locale/en-US.ini (tests/test-chat.cpp checks it).
	static const QHash<QString, QString> texts{
		{"Author.Anonymous", "Anonymous"},
		{"Author.Viewer", "Viewer"},
		{"Event.Raid", "%1 is raiding with %2 viewers"},
		{"Event.RaidOne", "%1 is raiding with 1 viewer"},
		{"Event.Reward", "%1 redeemed %2%3"},
		{"Event.RewardUnnamed", "%1 redeemed %2a reward"},
		{"Event.Sub", "%1 subscribed"},
		{"Event.SubMonths", "%1 subscribed for %2 months"},
		{"Event.GiftSub", "%1 gifted a sub"},
		{"Event.GiftSubTo", "%1 gifted a sub to %2"},
		{"Event.GiftSubAnonymous", "Anonymous gifted a sub"},
		{"Event.GiftSubAnonymousTo", "Anonymous gifted a sub to %1"},
		{"Event.PumpkinWin", "Congratulations, %1! They caught 10 pumpkins and got 100 Starvies"},
		{"Event.Gift", "%1 sent %2%3"},
		{"Event.GiftUnnamed", "%1 sent %2a gift"},
		{"Event.Follow", "%1 followed you"},
		{"Event.GiftUpgrade", "%1 is continuing the gift sub they got from %2"},
		{"Event.GiftUpgradeAnon", "%1 is continuing the gift sub they got"},
		{"Event.PrimeUpgrade", "%1 converted from Prime to a paid sub"},
		{"Event.PayForward", "%1 is paying forward the gift from %2"},
		{"Event.PayForwardCommunity", "%1 is paying it forward to the community"},
		{"Event.BitsBadge", "%1 unlocked the %2 bits badge"},
		{"Event.WatchStreak", "%1 watched %2 streams in a row"},
		{"Event.Charity", "%1 donated to %2"},
		{"Event.HypeTrainStart", "A Hype Train started! Level %1"},
		{"Event.HypeTrainEnd", "The Hype Train ended at level %1"},
		{"Mod.UnknownCommand", "%1 is not available here. Use /ban, /timeout or /unban."},
		{"Mod.NeedUser", "Missing the user: %1 user"},
		{"Mod.MissingScope", "The Twitch token lacks the %1 permission. Generate a new one with it."},
		{"Mod.NotModerator", "Twitch refused: your account is not a moderator of that channel or the user is a moderator."},
		{"Mod.Network", "Could not reach Twitch."},
		{"Mod.Failed", "Twitch answered: %1"},
		{"Mod.NotSent", "Twitch did not post the message: %1"},
		{"Mod.UserNotFound", "There is no Twitch user %1."},
		{"Mod.Deleted", "Message deleted."},
		{"Mod.Banned", "%1 banned."},
		{"Mod.Unbanned", "%1 unbanned."},
		{"Mod.TimedOut", "%1 timed out for %2."},
		{"Event.Bits", "%1 cheered %2 bits"},
		{"Event.Highlighted", "%1 highlighted their message"},
		{"Event.Gigantified", "%1 sent a gigantified emote"},
		{"Event.EmoteUnlock", "%1 unlocked an emote"},
		{"Event.GiftSubs", "%1 gifted %2 subs"},
		{"Event.GiftSubsAnonymous", "Anonymous gifted %1 subs"},
		{"Event.Chest", "%1 sent a treasure chest"},
		{"Event.ChestUnnamed", "Someone sent a treasure chest"},
		{"Detail.TwitchTokenInvalid", "Twitch token invalid or expired: no followers or redemptions"},
		{"Detail.TwitchTokenScopes", "Twitch token missing permissions: %1"},
		{"Event.KicksGift", "%1 sent %2"},
		{"Detail.WaitingLive", "waiting for the stream to start"},
		{"Error.Connect", "couldn't connect: %1"},
		{"Error.Responded", "%1 responded %2"},
		{"Error.Query", "couldn't reach %1 (%2)"},
		{"Error.Unexpected", "unexpected response from %1"},
		{"Error.Closed", "%1 closed the connection"},
		{"Error.Rejected", "%1 didn't accept the connection (something may have changed)"},
		{"Error.RejectedReason", "%1 rejected the connection (%2)"},
		{"Error.ChannelClosed", "%1 closed the chat channel"},
		{"Error.Reconnect", "%1 asked to reconnect"},
		{"Error.LiveEnded", "the live stream ended"},
		{"Error.LiveChatEnded", "the live chat ended"},
		{"Error.NoLiveChat", "the live stream has no chat available"},
		{"Error.YouTubeVideo", "couldn't open the YouTube video"},
		{"Error.TikTokNoUser", "the user doesn't exist or can't go live"},
		{"Error.SignLimit", "Euler Stream (TikTok signing): too many connections, retrying in 10 min"},
		{"Error.SignResponded", "Euler Stream (TikTok signing) responded %1"},
		{"Error.SignNoServer", "Euler Stream didn't return the TikTok server"},
		{"Error.Compressed", "TikTok sent compressed messages (%1)"},
		{"Error.KickChannel", "couldn't look up the Kick channel (%1). Enter the chat by hand: kick:%2#ID"},
		{"Error.KickNoChat", "couldn't find the Kick channel's chat. Enter it by hand: kick:%1#ID"},
		{"Error.Pusher", "Pusher %1: %2"},
		{"Error.Suspended", "channel suspended or doesn't exist"},
	};
	return texts;
}

QString translate(const Text &text, const Translator &translator)
{
	if (text.key.isEmpty())
		return text.args.value(0);
	QString pattern = translator ? translator(text.key) : QString();
	if (pattern.isEmpty() || pattern == text.key)
		pattern = englishTexts().value(text.key, text.key);
	return fillArgs(pattern, text.args);
}

void localizeMessage(QJsonObject &message, const Translator &translator)
{
	const QString systemKey = message.value("systemKey").toString();
	if (!systemKey.isEmpty()) {
		QStringList args;
		for (const QJsonValue v : message.value("systemArgs").toArray())
			args << v.toString();
		message.insert("system", translate(Text{systemKey, args}, translator));
	}
	const QString authorKey = message.value("authorKey").toString();
	if (!authorKey.isEmpty())
		message.insert("author", translate(Text{authorKey, {}}, translator));
}

QJsonObject textPart(const QString &text)
{
	return QJsonObject{{"type", "text"}, {"text", text}};
}

QString avatarKey(const QJsonObject &message)
{
	if (message.contains("avatar") || message.value("channel").toString() == QLatin1String("demo"))
		return {};
	const QString platform = message.value("platform").toString();
	if (platform == QLatin1String("twitch")) {
		const QString id = message.value("authorId").toString();
		return id.isEmpty() ? QString() : QStringLiteral("twitch:") + id;
	}
	if (platform == QLatin1String("kick")) {
		// Va en la dirección de la consulta: solo lo que puede ser un slug.
		static const QRegularExpression valid(QStringLiteral("^[a-z0-9_-]{1,64}$"));
		const QString slug = message.value("login").toString();
		return valid.match(slug).hasMatch() ? QStringLiteral("kick:") + slug : QString();
	}
	return {};
}

QJsonObject emotePart(const QString &url, const QString &name)
{
	return QJsonObject{{"type", "emote"}, {"url", url}, {"name", name}};
}

QJsonObject makeMessage(const QString &platform, const QString &channel, const QString &author, const QJsonArray &parts,
			const MessageOptions &o)
{
	QJsonObject m{
		{"id", o.id.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces) : o.id},
		{"platform", platform},
		{"channel", channel},
		{"author", author},
		{"badges", QJsonArray::fromStringList(o.badges)},
		{"parts", parts},
		{"kind", o.kind},
		{"ts", QDateTime::currentMSecsSinceEpoch() / 1000.0},
	};
	if (!o.color.isEmpty())
		m.insert("color", o.color);
	if (!o.amount.isEmpty())
		m.insert("amount", o.amount);
	if (!o.systemText.isEmpty()) {
		m.insert("systemKey", o.systemText.key);
		m.insert("systemArgs", QJsonArray::fromStringList(o.systemText.args));
		m.insert("system", translate(o.systemText));
	} else if (!o.system.isEmpty()) {
		m.insert("system", o.system);
	}
	if (!o.authorKey.isEmpty())
		m.insert("authorKey", o.authorKey);
	if (!o.authorId.isEmpty())
		m.insert("authorId", o.authorId);
	if (o.action)
		m.insert("action", true);
	if (o.recovered)
		m.insert("recovered", true);
	if (o.avatar.startsWith(QLatin1String("https://")))
		m.insert("avatar", o.avatar);
	if (!o.login.isEmpty())
		m.insert("login", o.login);
	if (!o.badgeImages.isEmpty())
		m.insert("badgeImages", o.badgeImages);
	if (!o.replyAuthor.isEmpty())
		m.insert("reply", QJsonObject{{"author", o.replyAuthor}, {"text", o.replyText.left(300)}});
	if (o.first)
		m.insert("first", true);
	static const QRegularExpression hex(QStringLiteral("^#[0-9a-fA-F]{6}$"));
	if (hex.match(o.accent).hasMatch())
		m.insert("accent", o.accent.toLower());
	return m;
}

QJsonObject badgeImage(const QString &url, const QString &title, const QString &role)
{
	if (!url.startsWith(QLatin1String("https://")))
		return {};
	QJsonObject b{{"url", url}, {"title", title}};
	if (!role.isEmpty())
		b.insert("role", role);
	return b;
}

bool isChatEvent(const QJsonObject &object)
{
	const QString type = object.value("type").toString();
	return type == QLatin1String("poll") || type == QLatin1String("pinned") || type == QLatin1String("roomstate");
}

QJsonObject pollEvent(const QString &platform, const QString &id, const QString &title, const QString &kind,
		      const QList<QPair<QString, double>> &options, const QString &total, bool closed)
{
	QJsonArray list;
	for (const auto &[text, percent] : options)
		list.append(QJsonObject{{"text", text.left(120)}, {"percent", std::clamp(percent, 0.0, 100.0)}});
	QJsonObject e{{"type", "poll"}, {"platform", platform}, {"id", id},          {"title", title.left(200)},
		      {"kind", kind},   {"options", list},       {"closed", closed}};
	if (!total.isEmpty())
		e.insert("total", total);
	return e;
}

QJsonObject pinnedEvent(const QString &platform, const QJsonObject &message)
{
	return {{"type", "pinned"}, {"platform", platform}, {"message", message}};
}

QJsonObject roomStateEvent(const QString &platform, const QStringList &modes)
{
	return {{"type", "roomstate"}, {"platform", platform}, {"modes", QJsonArray::fromStringList(modes)}};
}

QJsonObject removeEvent(const QString &type, const QString &platform)
{
	return {{"type", type}, {"platform", platform}, {"remove", true}};
}

QJsonObject deleteMessage(const QString &platform, const QString &id)
{
	return QJsonObject{{"type", "delete"}, {"platform", platform}, {"id", id}};
}

QJsonObject deleteAuthor(const QString &platform, const QString &authorId, const QString &author)
{
	QJsonObject e{{"type", "delete"}, {"platform", platform}};
	if (!authorId.isEmpty())
		e.insert("authorId", authorId);
	if (!author.isEmpty())
		e.insert("author", author);
	return e;
}

QJsonObject clearChannel(const QString &platform)
{
	return QJsonObject{{"type", "delete"}, {"platform", platform}, {"all", true}};
}

bool isDeletion(const QJsonObject &object)
{
	return object.value("type").toString() == QLatin1String("delete");
}

bool deletionMatches(const QJsonObject &d, const QJsonObject &m)
{
	if (!isDeletion(d) || d.value("source").toString() != m.value("source").toString() ||
	    d.value("platform").toString() != m.value("platform").toString())
		return false;
	if (d.value("all").toBool())
		return true;
	const QString id = d.value("id").toString();
	if (!id.isEmpty())
		return id == m.value("id").toString();
	const QString authorId = d.value("authorId").toString();
	const QString messageAuthorId = m.value("authorId").toString();
	if (!authorId.isEmpty() && !messageAuthorId.isEmpty())
		return authorId == messageAuthorId;
	const QString author = d.value("author").toString();
	return !author.isEmpty() && author.compare(m.value("author").toString(), Qt::CaseInsensitive) == 0;
}

QJsonObject hideMessage(const QJsonObject &message)
{
	const QString source = message.value("source").toString();
	const QString id = message.value("id").toString();
	if (source.isEmpty() || id.isEmpty())
		return {};
	QJsonObject e = deleteMessage(message.value("platform").toString(), id);
	e.insert("source", source);
	return e;
}

QJsonObject hideAuthor(const QJsonObject &message)
{
	const QString source = message.value("source").toString();
	const QString author = message.value("author").toString();
	const QString authorId = message.value("authorId").toString();
	if (source.isEmpty() || (author.isEmpty() && authorId.isEmpty()))
		return {};
	QJsonObject e = deleteAuthor(message.value("platform").toString(), authorId, author);
	e.insert("source", source);
	return e;
}

QString messageText(const QJsonObject &message)
{
	QString text;
	for (const QJsonValue v : message.value("parts").toArray()) {
		const QJsonObject p = v.toObject();
		text += p.value("type").toString() == QLatin1String("emote") ? p.value("name").toString()
									       : p.value("text").toString();
	}
	return text;
}

int featuredTextLength(const QJsonObject &message)
{
	int n = int(message.value("system").toString().size());
	for (const QJsonValue v : message.value("parts").toArray()) {
		const QJsonObject p = v.toObject();
		n += p.value("type").toString() == QLatin1String("emote") ? 2 : int(p.value("text").toString().size());
	}
	return n;
}

int featuredDurationMs(int textLength, const FeaturedHidePolicy &policy)
{
	if (!policy.enabled)
		return -1;
	const qint64 wanted = qint64(policy.baseSeconds) * 1000 + qint64(policy.perCharMs) * std::max(0, textLength);
	const qint64 cap = qint64(policy.maxSeconds) * 1000;
	return int(std::clamp<qint64>(std::min(wanted, cap), 0, INT_MAX));
}

int featuredDurationMs(int textLength, const QList<FeaturedHidePolicy> &policies)
{
	int shortest = -1;
	for (const FeaturedHidePolicy &p : policies) {
		const int ms = featuredDurationMs(textLength, p);
		if (ms >= 0 && (shortest < 0 || ms < shortest))
			shortest = ms;
	}
	return shortest;
}

QString plainText(const QJsonObject &message)
{
	QString text = messageText(message);
	if (text.trimmed().isEmpty())
		text = message.value("system").toString();
	const QString author = message.value("author").toString();
	if (author.isEmpty())
		return text;
	if (text.isEmpty())
		return author;
	return author + (message.value("action").toBool() ? QStringLiteral(" ") : QStringLiteral(": ")) + text;
}

bool matchesSearch(const QJsonObject &message, const QString &query)
{
	const QStringList words = foldText(query).simplified().split(QChar(' '), Qt::SkipEmptyParts);
	if (words.isEmpty())
		return true;
	const QString haystack = foldText(message.value("author").toString() + QChar('\n') + messageText(message) +
					  QChar('\n') + message.value("system").toString());
	return std::all_of(words.cbegin(), words.cend(), [&haystack](const QString &w) { return haystack.contains(w); });
}

QStringList defaultHiddenUsers()
{
	return {"Nightbot", "StreamElements", "Streamlabs", "Moobot", "Fossabot", "Wizebot", "Botrix"};
}

FilterRules FilterRules::defaults()
{
	FilterRules r;
	r.hiddenUsers = defaultHiddenUsers();
	return r;
}

FilterRules FilterRules::fromJson(const QJsonObject &json)
{
	FilterRules r = defaults();
	const auto list = [](const QJsonValue &v) {
		QStringList out;
		for (const QJsonValue item : v.toArray())
			out << item.toString();
		return out;
	};
	if (json.contains("hiddenUsers"))
		r.hiddenUsers = list(json.value("hiddenUsers"));
	if (json.contains("blockedWords"))
		r.blockedWords = list(json.value("blockedWords"));
	r.hideCommands = json.value("hideCommands").toBool(r.hideCommands);
	return r;
}

QJsonObject FilterRules::toJson() const
{
	return QJsonObject{{"hiddenUsers", QJsonArray::fromStringList(hiddenUsers)},
			   {"hideCommands", hideCommands},
			   {"blockedWords", QJsonArray::fromStringList(blockedWords)}};
}

QString foldText(const QString &text)
{
	const QString decomposed = text.normalized(QString::NormalizationForm_D);
	QString out;
	out.reserve(decomposed.size());
	for (const QChar c : decomposed)
		if (c.category() != QChar::Mark_NonSpacing && c.category() != QChar::Mark_Enclosing)
			out += c;
	return out.toCaseFolded();
}

namespace {

QString filterText(const QJsonObject &message)
{
	QString text;
	for (const QJsonValue v : message.value("parts").toArray()) {
		const QJsonObject p = v.toObject();
		// An emote counts as a word break, so "hey <emote> word" is still checked.
		text += p.value("type").toString() == QLatin1String("text") ? p.value("text").toString()
									      : QStringLiteral(" ");
	}
	return text;
}

bool containsWord(const QString &foldedText, const QString &foldedWord)
{
	// Whole word: no letter, digit or underscore right before or after the match.
	const QRegularExpression re(QStringLiteral("(?<![\\p{L}\\p{N}_])%1(?![\\p{L}\\p{N}_])")
					    .arg(QRegularExpression::escape(foldedWord)),
				    QRegularExpression::UseUnicodePropertiesOption);
	return re.match(foldedText).hasMatch();
}

} // namespace

bool isFiltered(const QJsonObject &message, const FilterRules &rules)
{
	const QString author = foldText(message.value("author").toString().trimmed());
	for (const QString &user : rules.hiddenUsers) {
		const QString hidden = foldText(user.trimmed());
		if (!hidden.isEmpty() && hidden == author)
			return true;
	}

	const QString text = filterText(message);
	if (rules.hideCommands && message.value("kind").toString() == QLatin1String("chat")) {
		static const QRegularExpression command(QStringLiteral("^\\s*!\\S"));
		if (command.match(text).hasMatch())
			return true;
	}

	if (!rules.blockedWords.isEmpty()) {
		const QString folded = foldText(text);
		for (const QString &word : rules.blockedWords) {
			const QString w = foldText(word.trimmed());
			if (!w.isEmpty() && containsWord(folded, w))
				return true;
		}
	}
	return false;
}

QString platformName(const QString &platform)
{
	const platforms::Platform *p = platforms::find(platform);
	return p ? QString::fromUtf8(p->name) : platform;
}

QString linkifyHtml(const QString &text, const QString &linkColor)
{
	static const QRegularExpression url(QStringLiteral("\\b(?:https?://|www\\.)[^\\s<>\"]+"),
					    QRegularExpression::CaseInsensitiveOption);
	// Puntuación que suele ir pegada al final de un enlace pero no forma parte de él.
	static const QString trailing = QStringLiteral(".,;:!?)]}'\"");
	const QString style = linkColor.isEmpty() ? QString() : QStringLiteral(" style=\"color:%1;\"").arg(linkColor);
	QString out;
	qsizetype cur = 0;
	auto it = url.globalMatch(text);
	while (it.hasNext()) {
		const auto m = it.next();
		QString link = m.captured();
		while (!link.isEmpty() && trailing.contains(link.back()) &&
		       !(link.back() == ')' && link.count('(') >= link.count(')')))
			link.chop(1);
		if (link.size() <= 4)
			continue;
		const QString href = link.startsWith(QStringLiteral("www."), Qt::CaseInsensitive) ? "https://" + link : link;
		out += text.mid(cur, m.capturedStart() - cur).toHtmlEscaped();
		out += QStringLiteral("<a href=\"%1\"%2>%3</a>")
			       .arg(QString::fromUtf8(QUrl::fromUserInput(href).toEncoded()).toHtmlEscaped(), style,
				    link.toHtmlEscaped());
		cur = m.capturedStart() + link.size();
	}
	out += text.mid(cur).toHtmlEscaped();
	return out;
}

} // namespace chat
