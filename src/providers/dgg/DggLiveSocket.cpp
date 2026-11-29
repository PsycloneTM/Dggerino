#include "providers/dgg/DggLiveSocket.hpp"

#include "common/QLogging.hpp"
#include "providers/dgg/DggWebSocket.hpp"
#include "util/PostToThread.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>

#include <memory>
#include <string>
#include <utility>

namespace chatterino {

using namespace Qt::Literals;

namespace {

/// A connection must stay open this long to count as healthy
constexpr std::chrono::seconds STABLE_CONNECTION{5};

}  // namespace

std::optional<std::vector<DggLiveEmbed>> parseDggLiveEmbeds(
    const QJsonObject &message)
{
    if (message.value("type"_L1).toString() != "dggApi:embeds"_L1)
    {
        return std::nullopt;
    }

    const auto data = message.value("data"_L1);
    if (!data.isArray())
    {
        return std::nullopt;
    }

    std::vector<DggLiveEmbed> out;
    for (const auto &value : data.toArray())
    {
        const auto entry = value.toObject();

        DggLiveEmbed embed;
        embed.platform = entry.value("platform"_L1).toString();
        embed.id = entry.value("id"_L1).toString();
        if (embed.platform.isEmpty() || embed.id.isEmpty())
        {
            continue;
        }
        embed.count = static_cast<qint64>(entry.value("count"_L1).toDouble());

        const auto metadata = entry.value("mediaItem"_L1)
                                  .toObject()
                                  .value("metadata"_L1)
                                  .toObject();
        embed.displayName = metadata.value("displayName"_L1).toString();
        embed.title = metadata.value("title"_L1).toString();
        embed.previewUrl = metadata.value("previewUrl"_L1).toString();
        embed.live = metadata.value("live"_L1).toBool(false);

        // `null` when the platform doesn't tell
        if (const auto viewers = metadata.value("viewers"_L1);
            viewers.isDouble())
        {
            embed.viewers = static_cast<qint64>(viewers.toDouble());
        }

        out.push_back(std::move(embed));
    }
    return out;
}

struct DggLiveSocket::Listener final : public WebSocketListener {
    Listener(QPointer<DggLiveSocket> owner, uint64_t id)
        : owner(std::move(owner))
        , id(id)
    {
    }

    void onOpen() override
    {
        runInGuiThread([owner = this->owner, id = this->id] {
            if (owner)
            {
                owner->handleOpen(id);
            }
        });
    }

    void onTextMessage(QByteArray data) override
    {
        const auto document = QJsonDocument::fromJson(data);
        if (!document.isObject())
        {
            return;
        }

        // Everything else (VODs, hosting, events, ...) is of no use here
        const auto object = document.object();
        if (auto embeds = parseDggLiveEmbeds(object))
        {
            runInGuiThread([owner = this->owner, id = this->id,
                            embeds = std::move(*embeds)]() mutable {
                if (owner)
                {
                    owner->handleEmbeds(id, std::move(embeds));
                }
            });
        }
        else if (auto info = parseDggStreamInfoFrame(object))
        {
            runInGuiThread([owner = this->owner, id = this->id,
                            info = std::move(*info)]() mutable {
                if (owner)
                {
                    owner->handleStreamInfo(id, std::move(info));
                }
            });
        }
    }

    void onBinaryMessage(QByteArray /*data*/) override
    {
        // the site only sends text frames
    }

    void onClose(std::unique_ptr<WebSocketListener> /*self*/) override
    {
        runInGuiThread([owner = this->owner, id = this->id] {
            if (owner)
            {
                owner->handleClose(id);
            }
        });
    }

    QPointer<DggLiveSocket> owner;
    uint64_t id;
};

QUrl DggLiveSocket::defaultUrl()
{
    return QUrl(QStringLiteral("wss://live.destiny.gg/"));
}

DggLiveSocket::DggLiveSocket(QUrl url)
    : url_(std::move(url))
{
    this->retryTimer_.setSingleShot(true);
    QObject::connect(&this->retryTimer_, &QTimer::timeout, this, [this] {
        this->connectNow();
    });
}

DggLiveSocket::~DggLiveSocket()
{
    this->stop();
    this->pool_.reset();
}

void DggLiveSocket::start()
{
    if (this->wanted_)
    {
        return;
    }

    this->wanted_ = true;
    this->retryAttempts_ = 0;
    this->connectNow();
}

void DggLiveSocket::stop()
{
    this->wanted_ = false;
    this->retryTimer_.stop();
    this->generation_++;
    this->openedAt_.reset();
    this->handle_ = WebSocketHandle{};
}

void DggLiveSocket::connectNow()
{
    if (!this->wanted_)
    {
        return;
    }

    this->generation_++;
    this->retryAttempts_++;
    this->openedAt_.reset();

    if (!this->pool_)
    {
        this->pool_.emplace(QStringLiteral("dgg-live"));
    }

    // The browser sends this Origin, and the server may check it. Nothing
    // else is sent: no cookie, no login key.
    std::vector<std::pair<std::string, std::string>> headers;
    headers.emplace_back("Origin", "https://www.destiny.gg");

    qCDebug(chatterinoDgg) << "Connecting to" << this->url_
                           << "attempt:" << this->retryAttempts_;

    this->handle_ = this->pool_->createSocket(
        WebSocketOptions{
            .url = this->url_,
            .headers = std::move(headers),
        },
        std::make_unique<Listener>(QPointer<DggLiveSocket>(this),
                                   this->generation_));
}

void DggLiveSocket::handleOpen(uint64_t id)
{
    if (id != this->generation_)
    {
        return;
    }

    qCDebug(chatterinoDgg) << "Live connection opened";
    this->openedAt_ = std::chrono::steady_clock::now();
    this->opened.invoke();
}

void DggLiveSocket::handleEmbeds(uint64_t id, std::vector<DggLiveEmbed> embeds)
{
    if (id != this->generation_)
    {
        return;
    }

    this->embeds_ = std::move(embeds);
    this->embedsChanged.invoke(*this->embeds_);
}

void DggLiveSocket::handleStreamInfo(uint64_t id, DggStreamInfo info)
{
    if (id != this->generation_)
    {
        return;
    }

    this->streamInfo_ = std::move(info);
    this->streamInfoReceived.invoke(*this->streamInfo_);
}

void DggLiveSocket::handleClose(uint64_t id)
{
    if (id != this->generation_)
    {
        return;
    }

    this->handle_ = WebSocketHandle{};

    const bool stable = this->openedAt_.has_value() &&
                        (std::chrono::steady_clock::now() - *this->openedAt_) >=
                            STABLE_CONNECTION;
    this->openedAt_.reset();
    if (stable)
    {
        this->retryAttempts_ = 0;
    }

    if (!this->wanted_)
    {
        this->closed.invoke(std::chrono::milliseconds{0});
        return;
    }

    const auto delay = dggReconnectDelay(this->retryAttempts_);
    qCDebug(chatterinoDgg) << "Live connection closed, retrying in"
                           << delay.count() << "ms";
    this->retryTimer_.start(delay);
    this->closed.invoke(delay);
}

}  // namespace chatterino
