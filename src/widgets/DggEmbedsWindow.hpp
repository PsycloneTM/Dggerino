// SPDX-FileCopyrightText: 2026 Contributors to Chatterino <https://chatterino.com>
//
// SPDX-License-Identifier: MIT

#pragma once

#include "providers/dgg/DggLiveSocket.hpp"
#include "widgets/BasePopup.hpp"

#include <pajlada/signals/signalholder.hpp>
#include <QHash>
#include <QSet>
#include <QString>

#include <cstdint>
#include <vector>

class QLabel;
class QLineEdit;
class QPoint;
class QStandardItemModel;
class QTableView;

namespace chatterino {

class DggEmbedsFilterModel;
class Window;

/// The embeds that destiny.gg lists in the bar of its bigscreen page: the
/// streams chat is watching that are live. It is the DGG counterpart of
/// FollowedChannelsWindow.
///
/// The list is the one the site itself pushes over its live websocket (see
/// DggLiveSocket), so it has the same watcher counts and the same streams as
/// the site, and nothing is worked out here. The socket is anonymous. It is
/// shared with the rest of the DGG chat (the live indicator of the tab uses
/// it too) and owned by DggChatServer, so the window only listens to it.
///
/// Hovering a row shows the thumbnail the site sends for it. Those are
/// fetched from the platforms' own servers, and only for live embeds.
class DggEmbedsWindow : public BasePopup
{
    Q_OBJECT

public:
    explicit DggEmbedsWindow(Window *parent);
    ~DggEmbedsWindow() override;

private:
    struct Thumbnail {
        /// Base64 JPEG. Empty if the image couldn't be fetched or read.
        QString data;
        /// Milliseconds since the epoch
        qint64 fetchedAt{};
        /// The width of the image in `data`, in pixels
        int width{};
    };

    void addShortcuts() override;
    void themeChangedEvent() override;

    void connectLive();

    /// Rebuilds the rows from the list the site sent.
    void setEmbeds(std::vector<DggLiveEmbed> embeds);
    void rebuild();
    void updateStatus();
    void showContextMenu(QPoint position);

    void loadThumbnail(const QString &url);
    void applyThumbnail(const QString &url);
    void updateTooltip(int row);

    QString selectedPlatform() const;
    QString selectedId() const;

    struct {
        QLineEdit *search;
        QLabel *status;
        QStandardItemModel *model;
        DggEmbedsFilterModel *proxyModel;
        QTableView *list;
    } ui;

    /// The last list the site sent. Row `i` of the model is `embeds_[i]`.
    std::vector<DggLiveEmbed> embeds_;

    QHash<QString, Thumbnail> thumbnails_;
    QSet<QString> pendingThumbnails_;

    /// The connection is open right now
    bool connected_{};
    /// The site has sent its list since the socket was started
    bool received_{};
    /// How often the connection closed before the site sent anything
    unsigned failedAttempts_{};

    /// Owned by DggChatServer, which outlives the window
    DggLiveSocket *socket_{};
    pajlada::Signals::SignalHolder liveConnections_;
};

}  // namespace chatterino
