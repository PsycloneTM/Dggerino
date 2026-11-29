#include "providers/dgg/DggLiveSocket.hpp"

#include "Test.hpp"

#include <QJsonDocument>

using namespace chatterino;

namespace {

QJsonObject json(const char *text)
{
    return QJsonDocument::fromJson(text).object();
}

}  // namespace

TEST(DggLiveSocket, ParsesTheEmbedsList)
{
    const auto embeds = parseDggLiveEmbeds(json(R"({
      "type": "dggApi:embeds",
      "data": [
        {"platform": "kick", "id": "dggjams", "count": 12,
         "mediaItem": {"metadata": {
           "displayName": "dggjams", "title": "music", "live": true,
           "viewers": 340, "previewUrl": "https://example.com/a.webp"}}},
        {"platform": "angelthump", "id": "kiloss", "count": 3,
         "mediaItem": {"metadata": {"live": false, "viewers": null}}},
        {"platform": "", "id": "skipped", "count": 1}
      ]
    })"));

    ASSERT_TRUE(embeds.has_value());
    ASSERT_EQ(embeds->size(), 2U);

    const auto &first = embeds->at(0);
    EXPECT_EQ(first.platform, QString("kick"));
    EXPECT_EQ(first.id, QString("dggjams"));
    EXPECT_EQ(first.count, 12);
    EXPECT_EQ(first.displayName, QString("dggjams"));
    EXPECT_EQ(first.title, QString("music"));
    EXPECT_EQ(first.previewUrl, QString("https://example.com/a.webp"));
    EXPECT_TRUE(first.live);
    EXPECT_EQ(first.viewers, 340);

    const auto &second = embeds->at(1);
    EXPECT_FALSE(second.live);
    EXPECT_FALSE(second.viewers.has_value());
}

TEST(DggLiveSocket, AnEmptyListIsARealAnswer)
{
    const auto embeds =
        parseDggLiveEmbeds(json(R"({"type": "dggApi:embeds", "data": []})"));
    ASSERT_TRUE(embeds.has_value());
    EXPECT_TRUE(embeds->empty());
}

TEST(DggLiveSocket, OtherFramesAreIgnored)
{
    EXPECT_FALSE(parseDggLiveEmbeds(json(
                                         R"({"type": "dggApi:streamInfo",
                                             "data": {"streams": {}}})"))
                     .has_value());
    EXPECT_FALSE(
        parseDggLiveEmbeds(json(R"({"type": "dggApi:embeds", "data": {}})"))
            .has_value());
}
