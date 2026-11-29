// SPDX-FileCopyrightText: 2026 Contributors to Chatterino <https://chatterino.com>
//
// SPDX-License-Identifier: MIT

#include "widgets/DggEmbedsWindow.hpp"

#include "Application.hpp"
#include "controllers/hotkeys/HotkeyController.hpp"
#include "providers/dgg/DggChannel.hpp"
#include "providers/dgg/DggMessage.hpp"
#include "singletons/Settings.hpp"
#include "util/Clipboard.hpp"
#include "util/IncognitoBrowser.hpp"
#include "widgets/Window.hpp"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QDesktopServices>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QTableView>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace chatterino {

using namespace Qt::StringLiterals;

namespace {

constexpr auto PLATFORM_ROLE = Qt::UserRole;
constexpr auto SORT_ROLE = Qt::UserRole + 1;
constexpr auto ID_ROLE = Qt::UserRole + 2;
constexpr auto LIVE_ROLE = Qt::UserRole + 3;
constexpr auto WATCHERS_ROLE = Qt::UserRole + 4;

/// The site lists an embed once two people watch it.
constexpr qsizetype MIN_WATCHERS = 2;
/// Names shown in the cell, and in its tooltip
constexpr qsizetype CELL_NAMES = 5;
constexpr qsizetype TOOLTIP_NAMES = 30;
/// Entries of the "Open profile" menu
constexpr qsizetype PROFILE_ENTRIES = 20;

enum class Column : std::uint8_t {
    Embed,
    Watchers,
    Live,
    Watching,
    Count,
};

/// "a, b, c +4"
QString joinNames(const QStringList &nicks, qsizetype limit,
                  const QString &separator)
{
    if (nicks.size() <= limit)
    {
        return nicks.join(separator);
    }

    return nicks.first(limit).join(separator) + separator +
           u"+%1 more"_s.arg(nicks.size() - limit);
}

/// The link of the stream on its own site, for the platforms chat-gui makes
/// embeds of (see its HashLinkConverter). Nullopt for anything else.
std::optional<QUrl> platformUrl(const QString &platform, const QString &id)
{
    const auto encode = [](const QString &text) {
        return QString::fromUtf8(QUrl::toPercentEncoding(text, "/"));
    };

    if (platform == u"twitch"_s)
    {
        return QUrl(u"https://twitch.tv/"_s + encode(id));
    }
    if (platform == u"twitch-vod"_s)
    {
        return QUrl(u"https://twitch.tv/videos/"_s + encode(id));
    }
    if (platform == u"twitch-clip"_s)
    {
        return QUrl(u"https://clips.twitch.tv/"_s + encode(id));
    }
    if (platform == u"youtube"_s)
    {
        // `ID?t=5` carries a timestamp
        return QUrl(u"https://www.youtube.com/watch?v="_s +
                    encode(id.section(u'?', 0, 0)));
    }
    if (platform == u"rumble"_s)
    {
        return QUrl(u"https://rumble.com/embed/"_s + encode(id) + u"/"_s);
    }
    if (platform == u"angelthump"_s)
    {
        return QUrl(u"https://angelthump.com/"_s + encode(id));
    }
    if (platform == u"kick"_s)
    {
        return QUrl(u"https://kick.com/"_s + encode(id));
    }
    if (platform == u"kick-vod"_s)
    {
        // `<channel>/<video id>`
        const auto slash = id.indexOf(u'/');
        if (slash > 0 && slash < id.size() - 1)
        {
            return QUrl(u"https://kick.com/"_s + encode(id.left(slash)) +
                        u"/videos/"_s + encode(id.mid(slash + 1)));
        }
    }
    return std::nullopt;
}

void openUrl(const QUrl &url)
{
    if (getSettings()->openLinksIncognito && supportsIncognitoLinks())
    {
        openLinkIncognito(url.toString(QUrl::FullyEncoded));
        return;
    }
    QDesktopServices::openUrl(url);
}

}  // namespace

class DggEmbedsFilterModel final : public QSortFilterProxyModel
{
public:
    explicit DggEmbedsFilterModel(QObject *parent)
        : QSortFilterProxyModel(parent)
    {
    }

    void setQuery(const QString &query)
    {
        const auto trimmed = query.trimmed();
        if (this->query == trimmed)
        {
            return;
        }

        this->query = trimmed;
        this->invalidateFilter();
    }

    void setOnlyLive(bool onlyLive)
    {
        if (this->onlyLive == onlyLive)
        {
            return;
        }

        this->onlyLive = onlyLive;
        this->invalidateFilter();
    }

protected:
    bool filterAcceptsRow(int sourceRow,
                          const QModelIndex &sourceParent) const override
    {
        const auto first = this->sourceModel()->index(
            sourceRow, int(Column::Embed), sourceParent);
        if (this->onlyLive && !first.data(LIVE_ROLE).toBool())
        {
            return false;
        }

        if (this->query.isEmpty())
        {
            return true;
        }

        // the cell only shows a few names, so look in the whole list
        return first.data(Qt::DisplayRole)
                   .toString()
                   .contains(this->query, Qt::CaseInsensitive) ||
               first.data(WATCHERS_ROLE)
                   .toStringList()
                   .join(u' ')
                   .contains(this->query, Qt::CaseInsensitive);
    }

    bool lessThan(const QModelIndex &left,
                  const QModelIndex &right) const override
    {
        if (left.data(this->sortRole()) != right.data(this->sortRole()))
        {
            return QSortFilterProxyModel::lessThan(left, right);
        }

        const auto leftName =
            left.sibling(left.row(), int(Column::Embed)).data().toString();
        const auto rightName =
            right.sibling(right.row(), int(Column::Embed)).data().toString();
        const auto comparison =
            leftName.compare(rightName, Qt::CaseInsensitive);
        return this->sortOrder() == Qt::AscendingOrder ? comparison < 0
                                                       : comparison > 0;
    }

private:
    QString query;
    bool onlyLive{false};
};

DggEmbedsWindow::DggEmbedsWindow(const std::shared_ptr<DggChannel> &channel,
                                 Window *parent)
    : BasePopup(
          {BaseWindow::EnableCustomFrame, BaseWindow::DisableLayoutSave,
           BaseWindow::ClearBuffersOnDpiChange, BaseWindow::BoundsCheckOnShow},
          parent)
    , ui{
          .search = new QLineEdit(this),
          .onlyLive =
              new QCheckBox("Only platforms Destiny is live on", this),
          .status = new QLabel(this),
          .model = new QStandardItemModel(this),
          .proxyModel = new DggEmbedsFilterModel(this),
          .list = new QTableView(this),
      }
    , channel_(channel)
    , refreshTimer_(new QTimer(this))
{
    assert(channel != nullptr);

    this->setAttribute(Qt::WA_DeleteOnClose);
    this->setWindowTitle("DGG Embeds");
    this->resize(int(600 * this->scale()), int(400 * this->scale()));

    this->ui.search->setPlaceholderText("Search embeds or watchers");

    this->ui.model->setColumnCount(int(Column::Count));
    this->ui.model->setHorizontalHeaderLabels(
        {"Embed", "Watchers", "Destiny live", "Watching"});

    this->ui.proxyModel->setSourceModel(this->ui.model);
    this->ui.proxyModel->setSortRole(SORT_ROLE);
    this->ui.proxyModel->setSortCaseSensitivity(Qt::CaseInsensitive);

    this->ui.list->setModel(this->ui.proxyModel);
    this->ui.list->setAlternatingRowColors(true);
    this->ui.list->setSelectionBehavior(QAbstractItemView::SelectRows);
    this->ui.list->setSelectionMode(QAbstractItemView::SingleSelection);
    this->ui.list->setShowGrid(false);
    this->ui.list->setSortingEnabled(true);
    this->ui.list->sortByColumn(int(Column::Watchers), Qt::DescendingOrder);
    this->ui.list->setContextMenuPolicy(Qt::CustomContextMenu);
    this->ui.list->verticalHeader()->hide();
    this->ui.list->horizontalHeader()->setSectionResizeMode(
        QHeaderView::ResizeToContents);
    this->ui.list->horizontalHeader()->setSectionResizeMode(
        int(Column::Watching), QHeaderView::Stretch);

    auto *layout = new QVBoxLayout(this->getLayoutContainer());
    layout->addWidget(this->ui.search);
    layout->addWidget(this->ui.onlyLive);
    layout->addWidget(this->ui.status);
    layout->addWidget(this->ui.list);

    QObject::connect(this->ui.search, &QLineEdit::textChanged, this,
                     [this](const QString &query) {
                         this->ui.proxyModel->setQuery(query);
                         this->updateStatus();
                     });
    QObject::connect(this->ui.onlyLive, &QCheckBox::toggled, this,
                     [this](bool onlyLive) {
                         this->ui.proxyModel->setOnlyLive(onlyLive);
                         this->updateStatus();
                     });
    QObject::connect(this->ui.list, &QAbstractItemView::activated, this,
                     [this](const QModelIndex &) {
                         const auto platform = this->selectedPlatform();
                         const auto id = this->selectedId();
                         if (!platform.isEmpty() && !id.isEmpty())
                         {
                             openUrl(dggBigscreenUrl(platform, id));
                         }
                     });
    QObject::connect(this->ui.list, &QTableView::customContextMenuRequested,
                     this, &DggEmbedsWindow::showContextMenu);

    this->refreshTimer_->setSingleShot(true);
    this->refreshTimer_->setInterval(500);
    QObject::connect(this->refreshTimer_, &QTimer::timeout, this, [this] {
        this->refresh();
    });
    const auto scheduleRefresh = [this] {
        if (!this->refreshTimer_->isActive())
        {
            this->refreshTimer_->start();
        }
    };
    // both fire on the GUI thread
    this->signalHolder_.managedConnect(channel->onlineChanged, scheduleRefresh);
    this->signalHolder_.managedConnect(channel->streamDataChanged,
                                       scheduleRefresh);
    this->signalHolder_.managedConnect(getApp()->getHotkeys()->onItemsUpdated,
                                       [this] {
                                           this->clearShortcuts();
                                           this->addShortcuts();
                                       });

    this->addShortcuts();
    this->refresh();
}

bool DggEmbedsWindow::isFor(const DggChannel *channel) const
{
    return channel != nullptr && this->channel_.lock().get() == channel;
}

void DggEmbedsWindow::addShortcuts()
{
    HotkeyController::HotkeyMap actions{
        {"delete",
         [this](const std::vector<QString> &) -> QString {
             this->close();
             return {};
         }},
        {"reject", nullptr},
        {"accept", nullptr},
        {"scrollPage", nullptr},
        {"openTab", nullptr},
        {"search",
         [this](const std::vector<QString> &) -> QString {
             this->ui.search->setFocus();
             this->ui.search->selectAll();
             return {};
         }},
    };
    this->shortcuts_ = getApp()->getHotkeys()->shortcutsForCategory(
        HotkeyCategory::PopupWindow, actions, this);
}

void DggEmbedsWindow::refresh()
{
    const auto channel = this->channel_.lock();
    if (!channel)
    {
        // the chat was closed under the window
        this->close();
        return;
    }

    struct Group {
        QString platform;
        QString id;
        QStringList nicks;
    };

    // Platforms are compared without case, ids as they are written (a
    // YouTube id is case sensitive)
    std::map<QString, Group> groups;
    for (const auto &user : channel->onlineUsers())
    {
        if (user.watchingPlatform.isEmpty() || user.watchingId.isEmpty())
        {
            continue;
        }

        const auto platform = user.watchingPlatform.toLower();
        auto &group = groups[platform + u'/' + user.watchingId];
        group.platform = platform;
        group.id = user.watchingId;
        group.nicks.push_back(user.nick);
    }

    const auto &livePlatforms = channel->streamInfo().platforms;

    QString selectedKey;
    if (this->ui.list->currentIndex().isValid())
    {
        selectedKey = this->selectedPlatform() + u'/' + this->selectedId();
    }

    this->ui.list->setUpdatesEnabled(false);
    this->ui.model->removeRows(0, this->ui.model->rowCount());

    for (auto &[key, group] : groups)
    {
        if (group.nicks.size() < MIN_WATCHERS)
        {
            continue;
        }

        std::ranges::sort(group.nicks, [](const QString &a, const QString &b) {
            return a.compare(b, Qt::CaseInsensitive) < 0;
        });

        const auto live = livePlatforms.contains(group.platform);
        const auto embed = group.platform + u'/' + group.id;
        const auto names = joinNames(group.nicks, CELL_NAMES, u", "_s);

        QList<QStandardItem *> items;
        items.reserve(int(Column::Count));
        for (int column = 0; column < int(Column::Count); ++column)
        {
            auto *item = new QStandardItem;
            item->setEditable(false);
            items.append(item);
        }

        items[int(Column::Embed)]->setText(embed);
        items[int(Column::Embed)]->setData(embed.toCaseFolded(), SORT_ROLE);
        items[int(Column::Embed)]->setData(group.platform, PLATFORM_ROLE);
        items[int(Column::Embed)]->setData(group.id, ID_ROLE);
        items[int(Column::Embed)]->setData(live, LIVE_ROLE);
        items[int(Column::Embed)]->setData(group.nicks, WATCHERS_ROLE);

        items[int(Column::Watchers)]->setText(
            QString::number(group.nicks.size()));
        items[int(Column::Watchers)]->setData(int(group.nicks.size()),
                                              SORT_ROLE);

        items[int(Column::Live)]->setText(live ? u"Live"_s : QString());
        items[int(Column::Live)]->setData(live ? 1 : 0, SORT_ROLE);

        items[int(Column::Watching)]->setText(names);
        items[int(Column::Watching)]->setData(names.toCaseFolded(), SORT_ROLE);
        items[int(Column::Watching)]->setToolTip(
            joinNames(group.nicks, TOOLTIP_NAMES, u"\n"_s));

        this->ui.model->appendRow(items);
    }

    if (!selectedKey.isEmpty())
    {
        for (int row = 0; row < this->ui.proxyModel->rowCount(); ++row)
        {
            const auto index = this->ui.proxyModel->index(row, 0);
            if (index.data(PLATFORM_ROLE).toString() + u'/' +
                    index.data(ID_ROLE).toString() ==
                selectedKey)
            {
                this->ui.list->setCurrentIndex(index);
                break;
            }
        }
    }
    this->ui.list->setUpdatesEnabled(true);

    this->updateStatus();
}

void DggEmbedsWindow::updateStatus()
{
    const auto channel = this->channel_.lock();

    if (this->ui.proxyModel->rowCount() > 0)
    {
        this->ui.status->clear();
    }
    else if (channel && channel->onlineCount() == 0)
    {
        this->ui.status->setText("Waiting for the user list...");
    }
    else if (this->ui.model->rowCount() > 0)
    {
        this->ui.status->setText("No matching embeds.");
    }
    else
    {
        this->ui.status->setText("No embed has two or more watchers yet.");
    }

    this->ui.status->setVisible(!this->ui.status->text().isEmpty());
}

QString DggEmbedsWindow::selectedPlatform() const
{
    return this->ui.list->currentIndex()
        .sibling(this->ui.list->currentIndex().row(), int(Column::Embed))
        .data(PLATFORM_ROLE)
        .toString();
}

QString DggEmbedsWindow::selectedId() const
{
    return this->ui.list->currentIndex()
        .sibling(this->ui.list->currentIndex().row(), int(Column::Embed))
        .data(ID_ROLE)
        .toString();
}

QStringList DggEmbedsWindow::selectedWatchers() const
{
    return this->ui.list->currentIndex()
        .sibling(this->ui.list->currentIndex().row(), int(Column::Embed))
        .data(WATCHERS_ROLE)
        .toStringList();
}

void DggEmbedsWindow::showContextMenu(QPoint position)
{
    this->ui.list->setCurrentIndex(this->ui.list->indexAt(position));
    const auto platform = this->selectedPlatform();
    const auto id = this->selectedId();
    if (platform.isEmpty() || id.isEmpty())
    {
        return;
    }

    const auto bigscreen = dggBigscreenUrl(platform, id);
    const auto original = platformUrl(platform, id);
    const auto watchers = this->selectedWatchers();

    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);

    menu->addAction("Open &bigscreen in browser", this, [bigscreen] {
        openUrl(bigscreen);
    });
    if (original)
    {
        menu->addAction("Open &platform link", this, [url = *original] {
            openUrl(url);
        });
    }
    menu->addSeparator();

    menu->addAction("&Copy bigscreen link", this, [bigscreen] {
        crossPlatformCopy(bigscreen.toString(QUrl::FullyEncoded));
    });
    if (original)
    {
        menu->addAction("Copy platform &link", this, [url = *original] {
            crossPlatformCopy(url.toString(QUrl::FullyEncoded));
        });
    }

    if (!watchers.isEmpty())
    {
        menu->addSeparator();
        auto *profiles = menu->addMenu("Open &profile of");
        for (const auto &nick : watchers.first(
                 std::min<qsizetype>(watchers.size(), PROFILE_ENTRIES)))
        {
            profiles->addAction(nick, this, [nick] {
                openUrl(dggProfileUrl(nick));
            });
        }
        if (watchers.size() > PROFILE_ENTRIES)
        {
            profiles
                ->addAction(u"+%1 more in the tooltip"_s.arg(watchers.size() -
                                                             PROFILE_ENTRIES))
                ->setEnabled(false);
        }
    }

    menu->popup(this->ui.list->viewport()->mapToGlobal(position));
}

}  // namespace chatterino
