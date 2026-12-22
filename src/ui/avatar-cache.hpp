#pragma once

// La foto de perfil de quien escribe en el chat. YouTube, TikTok y Starvios la mandan con el
// mensaje; en Twitch y Kick se pide aparte (una vez por persona) y se guarda en memoria.

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>

class AvatarCache : public QObject {
	Q_OBJECT

public:
	static AvatarCache &instance();

	// La dirección de la foto del autor: la del mensaje o la ya consultada. Vacía si no tiene o
	// todavía no se sabe; en ese caso se pide y, si aparece, se emite ready().
	QString get(const QJsonObject &message);
	// El mensaje con su "avatar" puesto cuando se conoce (get() + insert).
	QJsonObject withAvatar(const QJsonObject &message);
	void shutdown();

signals:
	// key: chat::avatarKey() de los mensajes de esa persona.
	void ready(const QString &key, const QString &url);

private:
	AvatarCache();
	void flushTwitch();
	void nextKick();
	void store(const QString &key, const QString &url);

	QHash<QString, QString> urls_; // vacío = consultado y sin foto
	QSet<QString> pending_;
	QStringList twitchQueue_, kickQueue_;
	QTimer twitchTimer_;
	bool twitchBusy_ = false, kickBusy_ = false;
	qint64 twitchRetryAt_ = 0, kickRetryAt_ = 0; // tras un fallo no se insiste por un rato
	QThreadPool pool_;
	bool shutdown_ = false;
};
