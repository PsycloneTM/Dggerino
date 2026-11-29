// SPDX-FileCopyrightText: 2026 Contributors to Chatterino <https://chatterino.com>
//
// SPDX-License-Identifier: MIT

#pragma once

#include "widgets/BasePopup.hpp"

#include <QString>

#include <memory>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPoint;
class QStandardItemModel;
class QTableView;
class QTimer;

namespace chatterino {

class DggChannel;
class DggEmbedsFilterModel;
class Window;

/// The embeds that people in destiny.gg chat are watching right now, like the
/// list on the site: one row per embed, with at least two watchers. It is the
/// DGG counterpart of FollowedChannelsWindow.
///
/// Rows are built from the `watching` field of the users connected to chat
/// (DggChannel::onlineUsers()), so a count is the number of chatters known to
/// watch the embed, not its viewers on the platform. The stream info of the
/// site only says which platforms the broadcast is live on, which is why
/// "Destiny live" is shown per platform and not per embed.
class DggEmbedsWindow : public BasePopup
{
    Q_OBJECT

public:
    DggEmbedsWindow(const std::shared_ptr<DggChannel> &channel, Window *parent);

    /// Whether the window lists the embeds of this channel.
    bool isFor(const DggChannel *channel) const;

private:
    void addShortcuts() override;

    /// Rebuilds the rows from the channel. Closes the window if the channel
    /// is gone.
    void refresh();
    void updateStatus();
    void showContextMenu(QPoint position);

    QString selectedPlatform() const;
    QString selectedId() const;
    QStringList selectedWatchers() const;

    struct {
        QLineEdit *search;
        QCheckBox *onlyLive;
        QLabel *status;
        QStandardItemModel *model;
        DggEmbedsFilterModel *proxyModel;
        QTableView *list;
    } ui;

    std::weak_ptr<DggChannel> channel_;

    /// Joins, quits and stream updates arrive in bursts: the rows are rebuilt
    /// at most every 500 ms.
    QTimer *refreshTimer_{};
};

}  // namespace chatterino
