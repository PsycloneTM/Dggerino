// SPDX-FileCopyrightText: 2026 Contributors to Chatterino <https://chatterino.com>
//
// SPDX-License-Identifier: MIT

#include "widgets/DggEmbedsWindow.hpp"

#include "Application.hpp"
#include "common/network/NetworkCommon.hpp"
#include "common/network/NetworkRequest.hpp"
#include "common/network/NetworkResult.hpp"
#include "controllers/hotkeys/HotkeyController.hpp"
#include "providers/dgg/DggChatServer.hpp"
#include "providers/dgg/DggMessage.hpp"
#include "singletons/Settings.hpp"
#include "util/Clipboard.hpp"
#include "util/IncognitoBrowser.hpp"
#include "widgets/Window.hpp"

#include <QAbstractItemView>
#include <QBuffer>
#include <QDateTime>
#include <QDesktopServices>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QTableView>
#include <QUrl>
#include <QVBoxLayout>

#include <chrono>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace chatterino {

using namespace Qt::Literals;

namespace {

constexpr auto PLATFORM_ROLE = Qt::UserRole;
constexpr auto SORT_ROLE = Qt::UserRole + 1;
constexpr auto ID_ROLE = Qt::UserRole + 2;
constexpr auto PREVIEW_ROLE = Qt::UserRole + 3;

enum class Column : std::uint8_t {
    Stream,
    Platform,
    Watchers,
    Viewers,
    Title,
    Count,
};

/// A thumbnail is fetched again after this long, like the split header does
constexpr qint64 THUMBNAIL_MAX_AGE_MS = 5LL * 60 * 1000;
/// Thumbnails are scaled down to this width for the tooltip
constexpr int THUMBNAIL_WIDTH = 320;

/// The link of the stream on its own site, for the platforms chat-gui makes
/// embeds of (see its HashLinkConverter). Nullopt for anything else. The id
/// comes from the server, so it is escaped.
std::optional<QUrl> platformUrl(const QString &platform, const QString &id)
{
    const auto encoded = QString::fromUtf8(QUrl::toPercentEncoding(id));

    if (platform == u"twitch"_s)
    {
        return QUrl(u"https://www.twitch.tv/"_s + encoded);
    }
    if (platform == u"kick"_s)
    {
        return QUrl(u"https://kick.com/"_s + encoded);
    }
    if (platform == u"angelthump"_s)
    {
        return QUrl(u"https://angelthump.com/"_s + encoded);
    }
    if (platform == u"youtube"_s)
    {
        return QUrl(u"https://www.youtube.com/watch?v="_s + encoded);
    }
    if (platform == u"rumble"_s)
    {
        return QUrl(u"https://rumble.com/embed/"_s + encoded + u'/');
    }
    return std::nullopt;
}

void openLink(const QUrl &url)
{
    if (getSettings()->openLinksIncognito && supportsIncognitoLinks())
    {
        openLinkIncognito(url.toString(QUrl::FullyEncoded));
    }
    else
    {
        QDesktopServices::openUrl(url);
    }
}

/// The thumbnail as a base64 JPEG, scaled down for a tooltip. Empty if Qt
/// can't read the image (a `.webp` needs an image plugin).
QString encodeThumbnail(const QByteArray &data)
{
    QImage image;
    if (!image.loadFromData(data) || image.isNull())
    {
        return {};
    }

    if (image.width() > THUMBNAIL_WIDTH)
    {
        image = image.scaledToWidth(THUMBNAIL_WIDTH, Qt::SmoothTransformation);
    }

    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "JPG", 85))
    {
        return {};
    }
    return QString::fromLatin1(out.toBase64());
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

protected:
    bool filterAcceptsRow(int sourceRow,
                          const QModelIndex &sourceParent) const override
    {
        if (this->query.isEmpty())
        {
            return true;
        }

        for (int column = 0; column < int(Column::Count); ++column)
        {
            if (this->sourceModel()
                    ->index(sourceRow, column, sourceParent)
                    .data(Qt::DisplayRole)
                    .toString()
                    .contains(this->query, Qt::CaseInsensitive))
            {
                return true;
            }
        }
        return false;
    }

    bool lessThan(const QModelIndex &left,
                  const QModelIndex &right) const override
    {
        if (left.data(this->sortRole()) != right.data(this->sortRole()))
        {
            return QSortFilterProxyModel::lessThan(left, right);
        }

        const auto leftName =
            left.sibling(left.row(), int(Column::Stream)).data().toString();
        const auto rightName =
            right.sibling(right.row(), int(Column::Stream)).data().toString();
        const auto comparison =
            leftName.compare(rightName, Qt::CaseInsensitive);
        return this->sortOrder() == Qt::AscendingOrder ? comparison < 0
                                                       : comparison > 0;
    }

private:
    QString query;
};

DggEmbedsWindow::DggEmbedsWindow(Window *parent)
    : BasePopup(
          {BaseWindow::EnableCustomFrame, BaseWindow::DisableLayoutSave,
           BaseWindow::ClearBuffersOnDpiChange, BaseWindow::BoundsCheckOnShow},
          parent)
    , ui{
          .search = new QLineEdit(this),
          .status = new QLabel(this),
          .model = new QStandardItemModel(this),
          .proxyModel = new DggEmbedsFilterModel(this),
          .list = new QTableView(this),
      }
{
    this->setAttribute(Qt::WA_DeleteOnClose);
    this->setWindowTitle("DGG Embeds");
    this->resize(int(700 * this->scale()), int(400 * this->scale()));

    this->ui.search->setPlaceholderText("Search embeds");

    this->ui.model->setColumnCount(int(Column::Count));
    this->ui.model->setHorizontalHeaderLabels(
        {"Stream", "Platform", "Watchers", "Viewers", "Title"});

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
        int(Column::Title), QHeaderView::Stretch);

    auto *layout = new QVBoxLayout(this->getLayoutContainer());
    layout->addWidget(this->ui.search);
    layout->addWidget(this->ui.status);
    layout->addWidget(this->ui.list);

    QObject::connect(this->ui.search, &QLineEdit::textChanged, this,
                     [this](const QString &query) {
                         this->ui.proxyModel->setQuery(query);
                         this->updateStatus();
                     });
    QObject::connect(this->ui.list, &QAbstractItemView::activated, this,
                     [this](const QModelIndex &) {
                         const auto platform = this->selectedPlatform();
                         const auto id = this->selectedId();
                         if (!platform.isEmpty() && !id.isEmpty())
                         {
                             openLink(dggBigscreenUrl(platform, id));
                         }
                     });
    QObject::connect(this->ui.list, &QTableView::customContextMenuRequested,
                     this, &DggEmbedsWindow::showContextMenu);

    this->signalHolder_.managedConnect(getApp()->getHotkeys()->onItemsUpdated,
                                       [this] {
                                           this->clearShortcuts();
                                           this->addShortcuts();
                                       });

    this->addShortcuts();
    this->connectLive();
}

DggEmbedsWindow::~DggEmbedsWindow() = default;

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

void DggEmbedsWindow::themeChangedEvent()
{
    BasePopup::themeChangedEvent();
    this->rebuild();
}

void DggEmbedsWindow::connectLive()
{
    // The chat server keeps the connection open while a split shows the chat,
    // and it outlives every window, so this only listens
    this->socket_ = &getApp()->getDggChatServer()->liveSocket();

    this->connected_ = this->socket_->isOpen();
    this->received_ = this->socket_->embeds().has_value();

    this->liveConnections_.managedConnect(this->socket_->opened, [this] {
        this->connected_ = true;
        this->updateStatus();
    });
    this->liveConnections_.managedConnect(
        this->socket_->closed, [this](std::chrono::milliseconds /*retryIn*/) {
            this->connected_ = false;
            if (!this->received_)
            {
                this->failedAttempts_++;
            }
            this->updateStatus();
        });
    this->liveConnections_.managedConnect(
        this->socket_->embedsChanged,
        [this](const std::vector<DggLiveEmbed> &embeds) {
            this->received_ = true;
            this->setEmbeds(embeds);
        });

    // What the site sent before this window was opened
    if (this->socket_->embeds())
    {
        this->setEmbeds(*this->socket_->embeds());
    }
    this->updateStatus();
}

void DggEmbedsWindow::setEmbeds(std::vector<DggLiveEmbed> embeds)
{
    // The site repeats its list now and then. Don't rebuild for nothing, it
    // would reset the hover and the scroll position.
    const auto unchanged =
        embeds == this->embeds_ &&
        this->ui.model->rowCount() == static_cast<int>(embeds.size());
    if (unchanged)
    {
        this->updateStatus();
        return;
    }

    this->embeds_ = std::move(embeds);
    this->rebuild();
}

void DggEmbedsWindow::rebuild()
{
    QString selectedKey;
    if (this->ui.list->currentIndex().isValid())
    {
        selectedKey = this->selectedPlatform() + u'/' + this->selectedId();
    }

    this->ui.list->setUpdatesEnabled(false);
    this->ui.model->removeRows(0, this->ui.model->rowCount());

    QSet<QString> previews;
    for (const auto &embed : this->embeds_)
    {
        const auto platform = embed.platform.toLower();
        const auto name =
            embed.displayName.isEmpty() ? embed.id : embed.displayName;

        QList<QStandardItem *> items;
        items.reserve(int(Column::Count));
        for (int column = 0; column < int(Column::Count); ++column)
        {
            auto *item = new QStandardItem;
            item->setEditable(false);
            if (!embed.live)
            {
                // the site greys out a stream that isn't live
                item->setForeground(
                    this->palette().color(QPalette::Disabled, QPalette::Text));
            }
            items.append(item);
        }

        items[int(Column::Stream)]->setText(name);
        items[int(Column::Stream)]->setData(name.toCaseFolded(), SORT_ROLE);
        items[int(Column::Stream)]->setData(platform, PLATFORM_ROLE);
        items[int(Column::Stream)]->setData(embed.id, ID_ROLE);
        items[int(Column::Stream)]->setData(embed.previewUrl, PREVIEW_ROLE);

        items[int(Column::Platform)]->setText(platform);
        items[int(Column::Platform)]->setData(platform, SORT_ROLE);

        items[int(Column::Watchers)]->setText(QString::number(embed.count));
        items[int(Column::Watchers)]->setData(embed.count, SORT_ROLE);

        items[int(Column::Viewers)]->setText(
            embed.viewers ? QString::number(*embed.viewers) : QString());
        items[int(Column::Viewers)]->setData(embed.viewers.value_or(-1),
                                             SORT_ROLE);

        items[int(Column::Title)]->setText(embed.title);
        items[int(Column::Title)]->setData(embed.title.toCaseFolded(),
                                           SORT_ROLE);

        this->ui.model->appendRow(items);
        this->updateTooltip(this->ui.model->rowCount() - 1);

        if (embed.live && !embed.previewUrl.isEmpty())
        {
            previews.insert(embed.previewUrl);
        }
    }

    // forget the thumbnails of embeds that are gone
    for (auto it = this->thumbnails_.begin(); it != this->thumbnails_.end();)
    {
        if (previews.contains(it.key()))
        {
            ++it;
        }
        else
        {
            it = this->thumbnails_.erase(it);
        }
    }
    for (const auto &url : previews)
    {
        this->loadThumbnail(url);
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

void DggEmbedsWindow::loadThumbnail(const QString &url)
{
    const QUrl parsed(url);
    // the address comes from the server: only ever fetch https
    if (parsed.scheme() != u"https"_s || this->pendingThumbnails_.contains(url))
    {
        return;
    }

    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (const auto known = this->thumbnails_.constFind(url);
        known != this->thumbnails_.constEnd() &&
        now - known->fetchedAt < THUMBNAIL_MAX_AGE_MS)
    {
        return;
    }

    this->pendingThumbnails_.insert(url);
    NetworkRequest(parsed, NetworkRequestType::Get)
        .caller(this)
        .followRedirects(true)
        .onSuccess([this, url](const auto &result) {
            this->thumbnails_.insert(url,
                                     {encodeThumbnail(result.getData()),
                                      QDateTime::currentMSecsSinceEpoch()});
            this->applyThumbnail(url);
        })
        .onError([this, url](const auto & /*result*/) {
            // remembered, so a broken address isn't asked for again at once
            this->thumbnails_.insert(
                url, {QString(), QDateTime::currentMSecsSinceEpoch()});
        })
        .finally([this, url] {
            this->pendingThumbnails_.remove(url);
        })
        .execute();
}

void DggEmbedsWindow::applyThumbnail(const QString &url)
{
    for (std::size_t row = 0; row < this->embeds_.size(); ++row)
    {
        if (this->embeds_[row].previewUrl == url)
        {
            this->updateTooltip(static_cast<int>(row));
        }
    }
}

void DggEmbedsWindow::updateTooltip(int row)
{
    if (row < 0 || static_cast<std::size_t>(row) >= this->embeds_.size())
    {
        return;
    }

    const auto &embed = this->embeds_[static_cast<std::size_t>(row)];
    const auto name =
        embed.displayName.isEmpty() ? embed.id : embed.displayName;

    QString html;
    if (const auto thumbnail = this->thumbnails_.constFind(embed.previewUrl);
        thumbnail != this->thumbnails_.constEnd() && !thumbnail->data.isEmpty())
    {
        html += u"<img src=\"data:image/jpg;base64,"_s + thumbnail->data +
                u"\"><br>"_s;
    }
    html += u"<b>"_s + name.toHtmlEscaped() + u"</b>"_s;
    if (!embed.title.isEmpty())
    {
        html += u"<br>"_s + embed.title.toHtmlEscaped();
    }

    for (int column = 0; column < int(Column::Count); ++column)
    {
        if (auto *item = this->ui.model->item(row, column))
        {
            item->setToolTip(html);
        }
    }
}

void DggEmbedsWindow::updateStatus()
{
    if (!this->received_)
    {
        if (this->connected_)
        {
            this->ui.status->setText("Waiting for embeds...");
        }
        else if (!this->socket_->isWanted())
        {
            this->ui.status->setText("Not connected: no DGG chat is open.");
        }
        else if (this->failedAttempts_ > 0)
        {
            this->ui.status->setText(
                "Couldn't connect to destiny.gg. Retrying...");
        }
        else
        {
            this->ui.status->setText("Connecting to destiny.gg...");
        }
    }
    else if (!this->connected_)
    {
        // the rows are what the site said last. The connection is only
        // dropped for good once no split shows the chat anymore.
        this->ui.status->setText(this->socket_->isWanted()
                                     ? "Connection lost. Reconnecting..."
                                     : "Not connected: no DGG chat is open.");
    }
    else if (this->ui.proxyModel->rowCount() > 0)
    {
        this->ui.status->clear();
    }
    else if (this->ui.model->rowCount() > 0)
    {
        this->ui.status->setText("No matching embeds.");
    }
    else
    {
        this->ui.status->setText("No embeds are live right now.");
    }

    this->ui.status->setVisible(!this->ui.status->text().isEmpty());
}

QString DggEmbedsWindow::selectedPlatform() const
{
    const auto index = this->ui.list->currentIndex();
    return index.sibling(index.row(), int(Column::Stream))
        .data(PLATFORM_ROLE)
        .toString();
}

QString DggEmbedsWindow::selectedId() const
{
    const auto index = this->ui.list->currentIndex();
    return index.sibling(index.row(), int(Column::Stream))
        .data(ID_ROLE)
        .toString();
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

    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);

    menu->addAction("Open &bigscreen in browser", this, [bigscreen] {
        openLink(bigscreen);
    });
    if (original)
    {
        menu->addAction("Open &stream page", this, [url = *original] {
            openLink(url);
        });
    }
    menu->addSeparator();

    menu->addAction("&Copy bigscreen link", this, [bigscreen] {
        crossPlatformCopy(bigscreen.toString(QUrl::FullyEncoded));
    });
    if (original)
    {
        menu->addAction("Copy stream &link", this, [url = *original] {
            crossPlatformCopy(url.toString(QUrl::FullyEncoded));
        });
    }

    menu->popup(this->ui.list->viewport()->mapToGlobal(position));
}

}  // namespace chatterino
