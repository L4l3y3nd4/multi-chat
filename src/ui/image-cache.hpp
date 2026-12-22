#pragma once

// Descarga y guarda en memoria las imágenes de los emotes para el dock.

#include <QHash>
#include <QImage>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QThreadPool>

class ImageCache : public QObject {
	Q_OBJECT

public:
	static ImageCache &instance();

	// Devuelve la imagen si ya está; si no, la pide y emite ready() cuando llegue.
	QImage get(const QString &url);
	// Para un GIF que el dock va a animar: además de la imagen se guardan sus bytes (los últimos
	// pocos). Hay que pedirlo antes del primer get().
	void keepData(const QString &url);
	QByteArray data(const QString &url) const;
	void shutdown();

signals:
	void ready(const QString &url);

private:
	ImageCache();

	QHash<QString, QImage> images_;
	QSet<QString> pending_;
	QSet<QString> failed_;
	QSet<QString> keepData_;
	QHash<QString, QByteArray> data_;
	QStringList dataOrder_;
	QThreadPool pool_;
	bool shutdown_ = false;
};
