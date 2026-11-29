#pragma once

#include "common/websockets/WebSocketPool.hpp"
#include "providers/dgg/DggStream.hpp"

#include <pajlada/signals/signal.hpp>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

namespace chatterino {

/// One entry of `dggApi:embeds`: an embed that chat is watching and the site
/// lists in the bar of the bigscreen page.
struct DggLiveEmbed {
    /// `kick`, `angelthump`, `youtube`, ...
    QString platform;
    /// The channel or video id, as in the bigscreen link
    QString id;
    /// How many people watch it, as the site counts them
    qint64 count = 0;

    /// From the entry's `mediaItem.metadata`; empty if the site sent none.
    QString displayName;
    QString title;
    /// A picture of the stream, as the site shows it
    QString previewUrl;
    bool live = false;
    /// Viewers on the platform, if the site knows
    std::optional<qint64> viewers;

    bool operator==(const DggLiveEmbed &other) const = default;
};

/// Reads one frame of the live socket:
/// `{"type": "dggApi:embeds", "data": [{"platform": ..., "id": ...,
/// "count": ..., "mediaItem": {"metadata": {...}}}]}`.
///
/// Nullopt if the frame is of another type or has no list. An empty list is a
/// real answer: nothing is shown on the site.
std::optional<std::vector<DggLiveEmbed>> parseDggLiveEmbeds(
    const QJsonObject &message);

/// The connection to the websocket the destiny.gg site uses for its bigscreen
/// page (`wss://live.destiny.gg/`). The server pushes its frames as soon as
/// the connection opens, and nothing is sent to it. It is private to the
/// site and undocumented, so it may change without notice. Only the embeds
/// and the stream info are read here.
///
/// The connection is anonymous: neither a login key nor any other credential
/// is sent.
///
/// Everything runs on the GUI thread, except parsing, which happens on the
/// websocket thread. The signals are emitted on the GUI thread, so several
/// listeners (the chat server for the stream info, the embeds window for the
/// list) can share the one connection. A dropped
/// connection is retried with the same jittered exponential backoff as
/// DggWebSocket (see dggReconnectDelay()).
class DggLiveSocket : public QObject
{
public:
    static QUrl defaultUrl();

    explicit DggLiveSocket(QUrl url = defaultUrl());
    ~DggLiveSocket() override;

    Q_DISABLE_COPY_MOVE(DggLiveSocket)

    /// The handshake completed.
    pajlada::Signals::NoArgSignal opened;

    /// The connection closed. The argument is how long until the next
    /// attempt, or zero if none is scheduled (stopped).
    pajlada::Signals::Signal<std::chrono::milliseconds> closed;

    /// The site sent its list of embeds. Also available as embeds().
    pajlada::Signals::Signal<const std::vector<DggLiveEmbed> &> embedsChanged;

    /// The site told whether the broadcast is live. Also available as
    /// streamInfo().
    pajlada::Signals::Signal<const DggStreamInfo &> streamInfoReceived;

    /// Connects, and keeps reconnecting until stop() is called.
    void start();

    /// Disconnects and stops retrying.
    void stop();

    /// Whether start() was called and stop() wasn't since.
    bool isWanted() const
    {
        return this->wanted_;
    }

    bool isOpen() const
    {
        return this->openedAt_.has_value();
    }

    /// The last list of embeds the site sent, if it sent one on this run.
    /// Kept across reconnects, so a window opened later has something to
    /// show at once.
    const std::optional<std::vector<DggLiveEmbed>> &embeds() const
    {
        return this->embeds_;
    }

    /// The last stream info the site sent, if any.
    const std::optional<DggStreamInfo> &streamInfo() const
    {
        return this->streamInfo_;
    }

private:
    struct Listener;

    void connectNow();

    void handleOpen(uint64_t id);
    void handleEmbeds(uint64_t id, std::vector<DggLiveEmbed> embeds);
    void handleStreamInfo(uint64_t id, DggStreamInfo info);
    void handleClose(uint64_t id);

    QUrl url_;
    std::optional<WebSocketPool> pool_;
    WebSocketHandle handle_;
    QTimer retryTimer_;

    /// Identifies the current connection, so late events from an older one
    /// are ignored.
    uint64_t generation_ = 0;
    unsigned retryAttempts_ = 0;
    std::optional<std::chrono::steady_clock::time_point> openedAt_;
    bool wanted_ = false;

    std::optional<std::vector<DggLiveEmbed>> embeds_;
    std::optional<DggStreamInfo> streamInfo_;
};

}  // namespace chatterino
