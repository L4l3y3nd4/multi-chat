#pragma once

// Third-party emotes: 7TV, BetterTTV and FrankerFaceZ. Viewers with those browser extensions see
// them on Twitch (and 7TV's on Kick); without this they show up as plain words ("KEKW").
// Their public APIs need no account.

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace chat {
namespace emotes {

// Emote code (case-sensitive, a whole word of the message) → picture URL.
using Map = QHash<QString, QString>;

// Turned on and off from the settings (thread-safe; read by the connectors).
void setEnabled(bool enabled);
bool enabled();

// --- Parsers (pure) -------------------------------------------------------------------------
// A 7TV emote set ({emotes: [{id, name, data}]}) or a 7TV user ({emote_set: {...}}).
Map parse7tv(const QJsonObject &setOrUser);
// BetterTTV: the global list ([{id, code}]) or a channel ({channelEmotes, sharedEmotes}).
Map parseBttv(const QJsonValue &listOrChannel);
// FrankerFaceZ: {sets: {id: {emoticons: [{name, urls}]}}}; with default_sets, only those sets.
Map parseFfz(const QJsonObject &response);
// Replaces, in the text parts, each whole word that is an emote code with an emote part.
QJsonArray apply(const QJsonArray &parts, const Map &emotes);

// --- Network (blocking; connectors' threads) --------------------------------------------------
// The global emotes of the three services, fetched once every few hours for all connectors.
Map global();
// A Twitch channel's emotes on the three services, by its Twitch user id.
Map twitchChannel(const QString &twitchUserId);
// A Kick channel's 7TV emotes, by its Kick user id.
Map kickChannel(const QString &kickUserId);
// Only 7TV's global emotes (Kick has no BTTV or FFZ).
Map global7tv();

} // namespace emotes
} // namespace chat
