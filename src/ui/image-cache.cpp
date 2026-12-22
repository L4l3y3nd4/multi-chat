#include "image-cache.hpp"
#include "../net/net.hpp"

#include <QPointer>

namespace {
// Los GIF que se guardan enteros para animarlos: pocos y no muy pesados.
constexpr int kMaxData = 8;
constexpr size_t kMaxDataBytes = 8 * 1024 * 1024;
} // namespace

ImageCache &ImageCache::instance()
{
	static ImageCache *cache = new ImageCache();
	return *cache;
}

ImageCache::ImageCache()
{
	pool_.setMaxThreadCount(3);
}

QImage ImageCache::get(const QString &url)
{
	auto it = images_.constFind(url);
	if (it != images_.constEnd())
		return *it;
	if (shutdown_ || pending_.contains(url) || failed_.contains(url) || !url.startsWith("https://"))
		return {};

	if (images_.size() > 600)
		images_.clear();
	pending_.insert(url);
	QPointer<ImageCache> self(this);
	const bool keep = keepData_.contains(url);
	pool_.start([self, url, keep] {
		net::Response res = net::get(url.toStdString(), {}, keep ? 15000 : 8000);
		QImage image;
		QByteArray bytes;
		if (res.ok()) {
			image.loadFromData(reinterpret_cast<const uchar *>(res.body.data()), int(res.body.size()));
			if (keep && !image.isNull() && res.body.size() <= kMaxDataBytes)
				bytes = QByteArray(res.body.data(), qsizetype(res.body.size()));
		}
		QMetaObject::invokeMethod(
			self,
			[self, url, image, bytes] {
				if (!self)
					return;
				self->pending_.remove(url);
				if (image.isNull()) {
					self->failed_.insert(url);
					return;
				}
				if (!bytes.isEmpty()) {
					self->data_.insert(url, bytes);
					self->dataOrder_.append(url);
					while (self->dataOrder_.size() > kMaxData)
						self->data_.remove(self->dataOrder_.takeFirst());
				}
				self->images_.insert(url, image);
				emit self->ready(url);
			},
			Qt::QueuedConnection);
	});
	return {};
}

void ImageCache::keepData(const QString &url)
{
	if (keepData_.size() > 600)
		keepData_.clear();
	keepData_.insert(url);
}

QByteArray ImageCache::data(const QString &url) const
{
	return data_.value(url);
}

void ImageCache::shutdown()
{
	shutdown_ = true;
	pool_.waitForDone();
}
