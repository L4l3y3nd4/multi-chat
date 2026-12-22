#include "avatar-cache.hpp"
#include "../chat/message.hpp"
#include "../chat/platforms.hpp"

#include <QDateTime>
#include <QPointer>

namespace {
constexpr int kMaxEntries = 5000;
constexpr int kMaxQueue = 300;       // con el chat desbordado, las fotos más nuevas esperan
constexpr int kTwitchBatch = 100;    // ids por consulta
constexpr int kTwitchDelayMs = 400;  // junta a quienes escriben seguido en una sola consulta
constexpr qint64 kRetryMs = 30000;

qint64 now()
{
	return QDateTime::currentMSecsSinceEpoch();
}
} // namespace

AvatarCache &AvatarCache::instance()
{
	static AvatarCache *cache = new AvatarCache();
	return *cache;
}

AvatarCache::AvatarCache()
{
	pool_.setMaxThreadCount(2);
	twitchTimer_.setSingleShot(true);
	twitchTimer_.setInterval(kTwitchDelayMs);
	connect(&twitchTimer_, &QTimer::timeout, this, &AvatarCache::flushTwitch);
}

QString AvatarCache::get(const QJsonObject &message)
{
	const QString own = message.value("avatar").toString();
	if (!own.isEmpty())
		return own;
	const QString key = chat::avatarKey(message);
	if (key.isEmpty())
		return {};
	const auto it = urls_.constFind(key);
	if (it != urls_.constEnd())
		return *it;
	if (shutdown_ || pending_.contains(key))
		return {};
	const bool twitch = key.startsWith(QLatin1String("twitch:"));
	QStringList &queue = twitch ? twitchQueue_ : kickQueue_;
	if (queue.size() >= kMaxQueue || now() < (twitch ? twitchRetryAt_ : kickRetryAt_))
		return {};
	pending_.insert(key);
	queue.append(key);
	if (twitch) {
		if (!twitchBusy_ && !twitchTimer_.isActive())
			twitchTimer_.start();
	} else {
		nextKick();
	}
	return {};
}

QJsonObject AvatarCache::withAvatar(const QJsonObject &message)
{
	const QString url = get(message);
	if (url.isEmpty() || message.contains("avatar"))
		return message;
	QJsonObject out = message;
	out.insert("avatar", url);
	return out;
}

void AvatarCache::store(const QString &key, const QString &url)
{
	if (urls_.size() >= kMaxEntries)
		urls_.clear();
	pending_.remove(key);
	urls_.insert(key, url);
	if (!url.isEmpty())
		emit ready(key, url);
}

void AvatarCache::flushTwitch()
{
	if (twitchBusy_ || twitchQueue_.isEmpty() || shutdown_)
		return;
	const QStringList keys = twitchQueue_.mid(0, kTwitchBatch);
	twitchQueue_ = twitchQueue_.mid(keys.size());
	QStringList ids;
	for (const QString &key : keys)
		ids << key.mid(7);
	twitchBusy_ = true;
	QPointer<AvatarCache> self(this);
	pool_.start([self, keys, ids] {
		bool ok = false;
		const QHash<QString, QString> found = chat::twitch::fetchAvatars(ids, &ok);
		QMetaObject::invokeMethod(
			self,
			[self, keys, found, ok] {
				if (!self)
					return;
				self->twitchBusy_ = false;
				if (!ok) {
					// Falló la consulta: se olvidan para volver a pedirlas más adelante.
					for (const QString &key : keys)
						self->pending_.remove(key);
					for (const QString &key : std::as_const(self->twitchQueue_))
						self->pending_.remove(key);
					self->twitchQueue_.clear();
					self->twitchRetryAt_ = now() + kRetryMs;
					return;
				}
				for (const QString &key : keys)
					self->store(key, found.value(key.mid(7)));
				if (!self->twitchQueue_.isEmpty())
					self->twitchTimer_.start();
			},
			Qt::QueuedConnection);
	});
}

// Kick no tiene consulta por lotes: una persona cada vez.
void AvatarCache::nextKick()
{
	if (kickBusy_ || kickQueue_.isEmpty() || shutdown_)
		return;
	const QString key = kickQueue_.takeFirst();
	kickBusy_ = true;
	QPointer<AvatarCache> self(this);
	pool_.start([self, key] {
		const chat::Profile profile = chat::kick::fetchProfile(key.mid(5));
		QMetaObject::invokeMethod(
			self,
			[self, key, profile] {
				if (!self)
					return;
				self->kickBusy_ = false;
				if (profile.failed) {
					self->pending_.remove(key);
					for (const QString &queued : std::as_const(self->kickQueue_))
						self->pending_.remove(queued);
					self->kickQueue_.clear();
					self->kickRetryAt_ = now() + kRetryMs;
					return;
				}
				self->store(key, profile.avatar.startsWith(QLatin1String("https://")) ? profile.avatar
												     : QString());
				self->nextKick();
			},
			Qt::QueuedConnection);
	});
}

void AvatarCache::shutdown()
{
	shutdown_ = true;
	twitchTimer_.stop();
	pool_.waitForDone();
}
