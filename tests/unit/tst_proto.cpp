// SPDX-License-Identifier: EUPL-1.2
#include "proto/frame.h"
#include "proto/message.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

#include <bit>
#include <cmath>
#include <limits>
#include <random>

using namespace hobel;
using namespace hobel::proto;

namespace {

QString str(const char* text) {
    return QString::fromUtf8(text);
}

QByteArray hex(const char* digits) {
    return QByteArray::fromHex(digits);
}

QJsonObject json(const char* text) {
    return QJsonDocument::fromJson(text).object();
}

// A header that promises `size` bytes.
QByteArray header(quint32 size, char kind) {
    QByteArray bytes;
    for (int shift = 0; shift < 32; shift += 8)
        bytes += char(size >> shift & 0xFF);
    return bytes + kind;
}

QByteArray nested(int depth) {
    return QByteArray(depth, '[') + QByteArray(depth, ']');
}

QByteArray request(const QByteArray& params) {
    return "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"ping\",\"params\":" + params + '}';
}

QString codeOf(const std::variant<Request, BadRequest>& read) {
    const auto* bad = std::get_if<BadRequest>(&read);
    return bad ? bad->error.code() : QString();
}

} // namespace

class TestProto : public QObject {
    Q_OBJECT

private slots:
    void frames() {
        QCOMPARE(*frameBytes(FrameKind::Message, "{}"), hex("02000000017b7d"));
        QCOMPARE(*frameBytes(FrameKind::View, "a"), hex("010000000261"));
        QVERIFY(!frameBytes(FrameKind::Message, ""));
        QVERIFY(frameBytes(FrameKind::Message, QByteArray(kLargestMessage, 'x')));
        QVERIFY(!frameBytes(FrameKind::Message, QByteArray(kLargestMessage + 1, 'x')));
        QVERIFY(frameBytes(FrameKind::View, QByteArray(kLargestChunk, 'x')));
        QVERIFY(!frameBytes(FrameKind::View, QByteArray(kLargestChunk + 1, 'x')));
    }

    // Three frames at once and in every pair of cuts.
    void framesInPieces() {
        const QByteArray all = *frameBytes(FrameKind::Message, "{}") +
                               *frameBytes(FrameKind::View, "abc") +
                               *frameBytes(FrameKind::Message, "{\"a\":1}");
        for (qsizetype first = 0; first <= all.size(); ++first) {
            for (qsizetype second = first; second <= all.size(); ++second) {
                FrameReader reader(FrameReader::End::Client);
                std::vector<Frame> frames;
                for (QByteArrayView piece : {QByteArrayView(all).first(first),
                                             QByteArrayView(all).sliced(first, second - first),
                                             QByteArrayView(all).sliced(second)}) {
                    while (!piece.isEmpty())
                        if (auto frame = reader.read(piece))
                            frames.push_back(*std::move(frame));
                }
                QCOMPARE(reader.problem(), QString());
                QVERIFY(!reader.isPartial());
                QCOMPARE(frames.size(), 3U);
                QCOMPARE(frames[0].payload, "{}");
                QVERIFY(frames[1].kind == FrameKind::View);
                QCOMPARE(frames[1].payload, "abc");
                QVERIFY(frames[2].kind == FrameKind::Message);
                QCOMPARE(frames[2].payload, "{\"a\":1}");
            }
        }
    }

    void partialFrames() {
        const QByteArray all = *frameBytes(FrameKind::Message, "{}");
        for (qsizetype size = 0; size < all.size(); ++size) {
            FrameReader reader(FrameReader::End::Host);
            QByteArrayView bytes = QByteArrayView(all).first(size);
            QVERIFY(!reader.read(bytes));
            QVERIFY(bytes.isEmpty());
            QCOMPARE(reader.isPartial(), size > 0);
        }
    }

    void badFrames_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<bool>("toHost");
        QTest::newRow("kind 0") << header(1, 0) << false;
        QTest::newRow("kind 3") << header(1, 3) + "more" << false;
        QTest::newRow("kind 255") << header(1, char(255)) << false;
        QTest::newRow("no bytes") << header(0, 1) << true;
        QTest::newRow("message too long") << header(kLargestMessage + 1, 1) << true;
        QTest::newRow("longest there is") << header(0xFFFFFFFF, 1) << true;
        QTest::newRow("chunk too long") << header(kLargestChunk + 1, 2) << false;
        QTest::newRow("empty chunk") << header(0, 2) << false;
        QTest::newRow("view to the host") << header(1, 2) << true;
    }
    void badFrames() {
        QFETCH(const QByteArray, bytes);
        QFETCH(const bool, toHost);
        FrameReader reader(toHost ? FrameReader::End::Host : FrameReader::End::Client);
        QByteArrayView rest = bytes;
        QVERIFY(!reader.read(rest));
        QVERIFY(!reader.problem().isEmpty());
        QVERIFY(rest.isEmpty());
        // Nothing after it counts, and a loop until all is read comes to an end.
        const QByteArray good = *frameBytes(FrameKind::Message, "{}");
        rest = good;
        QVERIFY(!reader.read(rest));
        QVERIFY(rest.isEmpty());
    }

    void requests() {
        const auto read = readRequest(
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"command\",\"params\":{\"name\":\"layer."
            "rename\","
            "\"args\":{\"id\":\"l1\",\"name\":\"Ąžuolas\"},\"if_revision\":7,\"dry_run\":false}}",
            1);
        const auto* request = std::get_if<Request>(&read);
        QVERIFY(request);
        QCOMPARE(request->id, 2);
        QCOMPARE(request->method, str("command"));
        QCOMPARE(request->params,
                 json("{\"name\":\"layer.rename\",\"args\":{\"id\":\"l1\",\"name\":\"Ąžuolas\"},"
                      "\"if_revision\":7,\"dry_run\":false}"));

        const auto bare =
            readRequest(" {\"method\":\"ping\",\"id\":9007199254740991,\"jsonrpc\":\"2.0\"} ",
                        9007199254740990);
        QVERIFY(std::holds_alternative<Request>(bare));
        QCOMPARE(std::get<Request>(bare).params, QJsonObject());
    }

    void badRequests_data() {
        QTest::addColumn<QByteArray>("payload");
        QTest::addColumn<QString>("code");
        QTest::addColumn<int>("id"); // 0 for none
        const auto row = [](const char* name, const QByteArray& payload, const char* code, int id) {
            QTest::newRow(name) << payload << str(code) << id;
        };
        row("empty", "", "parse_error", 0);
        row("no JSON", "ping", "parse_error", 0);
        row("two values", "{} {}", "parse_error", 0);
        row("byte order mark", "\xEF\xBB\xBF{}", "parse_error", 0);
        row("same name twice", request("{\"a\":1,\"\\u0061\":1}"), "parse_error", 0);
        row("bad UTF-8", request("{\"a\":\"\xFF\"}"), "parse_error", 0);
        row("half a pair", request("{\"a\":\"\\ud800\"}"), "parse_error", 0);
        row("too deep", request("{\"a\":" + nested(63) + "}"), "parse_error", 0);
        row("decimal comma", request("{\"a\":1,5}"), "parse_error", 0);
        row("no number", request("{\"a\":NaN}"), "parse_error", 0);
        row("infinite", request("{\"a\":[0,1e999]}"), "parse_error", 0);
        row("near zero", request("{\"a\":1e-999}"), "parse_error", 0);
        row("integer too large", request("{\"a\":{\"b\":9007199254740992}}"), "parse_error", 0);
        row("integer too small", request("{\"a\":-9007199254740992}"), "parse_error", 0);

        row("empty object", "{}", "invalid_request", 0);
        row("array", "[" + request("{}") + "]", "invalid_request", 0);
        row("string", "\"ping\"", "invalid_request", 0);
        row("null", "null", "invalid_request", 0);
        row("no version", "{\"id\":5,\"method\":\"ping\"}", "invalid_request", 5);
        row("version 1", "{\"jsonrpc\":\"1.0\",\"id\":5,\"method\":\"ping\"}", "invalid_request",
            5);
        row("version a number", "{\"jsonrpc\":2.0,\"id\":5,\"method\":\"ping\"}", "invalid_request",
            5);
        row("no id", "{\"jsonrpc\":\"2.0\",\"method\":\"ping\"}", "invalid_request", 0);
        row("id null", "{\"jsonrpc\":\"2.0\",\"id\":null,\"method\":\"ping\"}", "invalid_request",
            0);
        row("id a string", "{\"jsonrpc\":\"2.0\",\"id\":\"5\",\"method\":\"ping\"}",
            "invalid_request", 0);
        row("id a fraction", "{\"jsonrpc\":\"2.0\",\"id\":5.5,\"method\":\"ping\"}",
            "invalid_request", 0);
        row("id 0", "{\"jsonrpc\":\"2.0\",\"id\":0,\"method\":\"ping\"}", "invalid_request", 0);
        row("id below 0", "{\"jsonrpc\":\"2.0\",\"id\":-5,\"method\":\"ping\"}", "invalid_request",
            0);
        row("id used", "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"ping\"}", "invalid_request", 0);
        row("id before", "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ping\"}", "invalid_request",
            0);
        row("no method", "{\"jsonrpc\":\"2.0\",\"id\":5}", "invalid_request", 5);
        row("method a number", "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":1}", "invalid_request", 5);
        row("another member", "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"ping\",\"extra\":1}",
            "invalid_request", 5);
        row("a reply", "{\"jsonrpc\":\"2.0\",\"id\":5,\"result\":{}}", "invalid_request", 5);

        row("params an array", request("[1]"), "invalid_params", 5);
        row("params null", request("null"), "invalid_params", 5);
    }
    void badRequests() {
        QFETCH(const QByteArray, payload);
        QFETCH(const QString, code);
        QFETCH(const int, id);
        const auto read = readRequest(payload, 4);
        const auto* bad = std::get_if<BadRequest>(&read);
        QVERIFY(bad);
        QCOMPARE(bad->error.code(), code);
        QVERIFY(!bad->error.message.isEmpty());
        QCOMPARE(bad->id.value_or(0), id);
        QCOMPARE(bad->error.closes(), code != u"invalid_params");

        // The reply can be read by the client and says the same.
        const auto reply = readFromHost(errorPayload(bad->id, bad->error, std::nullopt));
        const auto* response = std::get_if<Response>(&reply);
        QVERIFY(response);
        QCOMPARE(response->id, bad->id);
        const auto* error = std::get_if<RpcError>(&response->outcome);
        QVERIFY(error);
        QCOMPARE(error->code(), code);
        QCOMPARE(error->message, bad->error.message);
        QVERIFY(error->data.value(u"revision").isNull());
    }

    void deepestRequest() {
        QCOMPARE(codeOf(readRequest(request("{\"a\":" + nested(62) + "}"), 4)), QString());
    }

    // What the format allows arrives as it was sent.
    void values_data() {
        QTest::addColumn<QByteArray>("text");
        for (const char* text : {"0",
                                 "-1",
                                 "0.1",
                                 "-0.30000000000000004",
                                 "1e300",
                                 "5e-324",
                                 "1.7976931348623157e+308",
                                 "9007199254740991",
                                 "-9007199254740991",
                                 "\"\"",
                                 "\"\\u0000\"",
                                 "\"\\ud83e\\udeb5\"",
                                 "\"\\uffff\"",
                                 "true",
                                 "false",
                                 "null",
                                 "[]",
                                 "{}",
                                 "[1,\"a\",[null],{\"b\":{}}]",
                                 "{\"\":1,\"ė\":2,\"\\\"\":3}"})
            QTest::newRow(text) << QByteArray(text);
    }
    void values() {
        QFETCH(const QByteArray, text);
        const auto first = readRequest(request("{\"a\":" + text + "}"), 4);
        QVERIFY(std::holds_alternative<Request>(first));
        const Request sent = std::get<Request>(first);
        QCOMPARE(sent.params, json("{\"a\":" + text + "}"));
        const auto second = readRequest(*requestPayload(sent), 4);
        QVERIFY(std::holds_alternative<Request>(second));
        QCOMPARE(std::get<Request>(second).params, sent.params);
        QCOMPARE(std::get<Request>(second).method, sent.method);
        QCOMPARE(std::get<Request>(second).id, sent.id);
    }

    // Any double, also those whose shortest text looks like an integer too large to be one.
    void numbers() {
        std::mt19937_64 random(34);
        std::vector<double> all{9007199254740992.0,
                                -9007199254740992.0,
                                123456789012345680.0,
                                1e17,
                                1e22,
                                18446744073709551616.0,
                                0.5,
                                1e-5};
        while (all.size() < 20000) {
            const double value = std::bit_cast<double>(random());
            if (std::isfinite(value) && value != 0.0)
                all.push_back(value);
            all.push_back(double(random() >> (random() % 60)));
        }
        QJsonArray list;
        for (const double value : all)
            list.append(value);
        const auto read = readFromHost(*resultPayload(1, {{str("n"), list}}));
        QVERIFY(std::holds_alternative<Response>(read));
        const QJsonArray back =
            std::get<QJsonObject>(std::get<Response>(read).outcome).value(u"n").toArray();
        QCOMPARE(back.size(), list.size());
        for (std::size_t i = 0; i < all.size(); ++i)
            QCOMPARE(std::bit_cast<quint64>(back[qsizetype(i)].toDouble()),
                     std::bit_cast<quint64>(all[i]));
    }

    void whatCannotBeSent() {
        const auto sent = [](const QJsonValue& value) {
            return resultPayload(1, {{str("a"), value}}).has_value();
        };
        QVERIFY(sent(1.5));
        QVERIFY(!sent(std::numeric_limits<double>::infinity()));
        QVERIFY(!sent(std::numeric_limits<double>::quiet_NaN()));
        QVERIFY(!sent(QString(QChar(0xD800))));
        QJsonValue deep = QJsonArray();
        for (int i = 1; i < 62; ++i)
            deep = QJsonArray{deep};
        QVERIFY(sent(deep));
        QVERIFY(!std::holds_alternative<BadMessage>(
            readFromHost(*resultPayload(1, {{str("a"), deep}}))));
        QVERIFY(!sent(QJsonArray{deep}));
    }

    void replies() {
        const auto result = readFromHost(*resultPayload(7, {{str("revision"), 8}}));
        QCOMPARE(std::get<Response>(result).id, 7);
        QCOMPARE(std::get<QJsonObject>(std::get<Response>(result).outcome),
                 json("{\"revision\":8}"));

        const auto progress = readFromHost(
            *notificationPayload(str("progress"), json("{\"id\":2,\"fraction\":null}")));
        QCOMPARE(std::get<Notification>(progress).method, str("progress"));
        QCOMPARE(std::get<Notification>(progress).params, json("{\"id\":2,\"fraction\":null}"));

        // Later minor versions can add members.
        QVERIFY(std::holds_alternative<Response>(
            readFromHost("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{},\"time\":3}")));
        QVERIFY(std::holds_alternative<Notification>(
            readFromHost("{\"jsonrpc\":\"2.0\",\"method\":\"new.thing\",\"time\":3}")));
    }

    // The example of the protocol.
    void errors() {
        const QByteArray bytes =
            errorPayload(3,
                         rpcError(str("revision_conflict"), str("Project changed"),
                                  str("Read project.info and reconsider the edit.")),
                         8);
        QCOMPARE(json(bytes), json("{\"jsonrpc\":\"2.0\",\"id\":3,\"error\":{\"code\":-32001,"
                                   "\"message\":\"Project changed\","
                                   "\"data\":{\"code\":\"revision_conflict\",\"revision\":8,"
                                   "\"hint\":\"Read project.info and reconsider the edit.\"}}}"));

        doc::Error refused;
        refused.code = str("out_of_range");
        refused.message = str("Too large.");
        refused.argument = str("radius");
        refused.step = 0;
        const RpcError error = rpcError(refused);
        QCOMPARE(error.number, -32010);
        QCOMPARE(error.data, json("{\"code\":\"out_of_range\",\"field\":\"radius\",\"step\":0}"));
        QCOMPARE(error.hint(), QString());

        const RpcError limit =
            rpcError(str("limit"), str("Too much."), {}, json("{\"measured\":9,\"allowed\":8}"));
        QCOMPARE(limit.number, -32004);
        QCOMPARE(limit.data, json("{\"code\":\"limit\",\"measured\":9,\"allowed\":8}"));
    }

    void errorNumbers() {
        const std::pair<const char*, int> all[] = {{"parse_error", -32700},
                                                   {"invalid_request", -32600},
                                                   {"method_not_found", -32601},
                                                   {"invalid_params", -32602},
                                                   {"internal_error", -32603},
                                                   {"version", -32000},
                                                   {"revision_conflict", -32001},
                                                   {"busy", -32002},
                                                   {"cancelled", -32003},
                                                   {"limit", -32004},
                                                   {"stale_instance", -32005},
                                                   {"closing", -32006},
                                                   {"items_changed", -32007},
                                                   {"not_allowed", -32008},
                                                   {"no_history", -32010},
                                                   {"file_changed", -32010},
                                                   {"no_gui", -32010}};
        for (const auto& [code, number] : all)
            QCOMPARE(rpcError(str(code), str("x")).number, number);
    }

    // An error always gets through, whatever a command put into its text.
    void errorsThatCannotBeSent() {
        for (const QString& text : {QString(QChar(0xDC00)), QString(kLargestMessage, u'x')}) {
            const auto read = readFromHost(errorPayload(2, rpcError(str("busy"), text), 5));
            QVERIFY(std::holds_alternative<Response>(read));
            const auto& response = std::get<Response>(read);
            QCOMPARE(response.id, 2);
            QCOMPARE(std::get<RpcError>(response.outcome).code(), str("internal_error"));
            QCOMPARE(std::get<RpcError>(response.outcome).data.value(u"revision").toInt(), 5);
        }
    }

    void badFromHost_data() {
        QTest::addColumn<QByteArray>("payload");
        int count = 0;
        for (const char* payload :
             {"",
              "[]",
              "{}",
              "{\"jsonrpc\":\"2.0\"}",
              "{\"id\":1,\"result\":{}}",
              "{\"jsonrpc\":\"2.0\",\"id\":1}",
              "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[]}",
              "{\"jsonrpc\":\"2.0\",\"id\":null,\"result\":{}}",
              "{\"jsonrpc\":\"2.0\",\"id\":0,\"result\":{}}",
              "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"result\":{}}",
              "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":1e999}}",
              "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}",
              "{\"jsonrpc\":\"2.0\",\"result\":{}}",
              "{\"jsonrpc\":\"2.0\",\"method\":1}",
              "{\"jsonrpc\":\"2.0\",\"method\":\"a\",\"params\":[]}",
              "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":3}",
              "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":1,\"message\":\"a\"}}",
              "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":\"1\",\"message\":\"a\",\"data\":{"
              "\"code\":\"b\"}}}",
              "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":1,\"data\":{\"code\":\"b\"}}}",
              "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{},\"error\":"
              "{\"code\":1,\"message\":\"a\",\"data\":{\"code\":\"b\"}}}"})
            QTest::newRow(qPrintable(QString::number(++count))) << QByteArray(payload);
    }
    void badFromHost() {
        QFETCH(const QByteArray, payload);
        const auto read = readFromHost(payload);
        QVERIFY(std::holds_alternative<BadMessage>(read));
        QVERIFY(!std::get<BadMessage>(read).problem.isEmpty());
    }

    // Damaged streams give frames or a problem, and never more than arrived.
    void randomStreams() {
        std::mt19937 random(35);
        const QByteArray good =
            *frameBytes(FrameKind::Message,
                        request("{\"a\":[1,2.5,\"x\\u00e9\"],\"b\":{\"c\":null}}")) +
            *frameBytes(FrameKind::View, QByteArray(40, '\7')) +
            *frameBytes(FrameKind::Message,
                        "{\"jsonrpc\":\"2.0\",\"id\":3,\"error\":{\"code\":1}}");
        for (int round = 0; round < 50000; ++round) {
            QByteArray bytes = good;
            for (auto i = random() % 4; i > 0; --i)
                bytes[qsizetype(random() % std::size_t(bytes.size()))] = char(random());
            bytes.truncate(qsizetype(random() % std::size_t(bytes.size() + 1)));
            FrameReader reader(random() % 2 ? FrameReader::End::Host : FrameReader::End::Client);
            qsizetype given = 0;
            QByteArrayView all = bytes;
            while (!all.isEmpty() && reader.problem().isEmpty()) {
                const auto size = std::min<qsizetype>(all.size(), 1 + qsizetype(random() % 50));
                QByteArrayView piece = all.first(size);
                all = all.sliced(size);
                while (!piece.isEmpty() && reader.problem().isEmpty()) {
                    const auto frame = reader.read(piece);
                    if (!frame)
                        continue;
                    given += frame->payload.size() + 5;
                    if (const auto read = readRequest(frame->payload, 0);
                        std::holds_alternative<Request>(read))
                        QVERIFY(requestPayload(std::get<Request>(read)));
                    (void)readFromHost(frame->payload);
                }
            }
            QVERIFY(given <= bytes.size());
        }
    }

    // The largest message must not keep the host from answering pings.
    void largestMessages_data() {
        QTest::addColumn<QByteArray>("part");
        QTest::newRow("numbers") << QByteArray("1,");
        QTest::newRow("arrays") << QByteArray("[],");
        QTest::newRow("strings") << QByteArray("\"\\n\",");
    }
    void largestMessages() {
        QFETCH(const QByteArray, part);
        QByteArray list = "[" + part.repeated(kLargestMessage / part.size() - 30);
        list.back() = ']';
        const QByteArray payload = request("{\"a\":" + list + "}");
        QVERIFY(payload.size() <= kLargestMessage);
        QBENCHMARK_ONCE {
            QCOMPARE(codeOf(readRequest(payload, 4)), QString());
        }
    }
    void manyMembers() {
        QByteArray members = "{";
        for (int i = 0; members.size() < kLargestMessage - 100; ++i)
            members += '"' + QByteArray::number(i * 7919 % 1000003) + "x" + QByteArray::number(i) +
                       "\":0,";
        members.back() = '}';
        QBENCHMARK_ONCE {
            QCOMPARE(codeOf(readRequest(request(members), 4)), QString());
        }
    }
};

QTEST_GUILESS_MAIN(TestProto)
#include "tst_proto.moc"
