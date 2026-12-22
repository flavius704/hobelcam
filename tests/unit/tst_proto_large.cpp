// SPDX-License-Identifier: EUPL-1.2
#include "proto/frame.h"
#include "proto/message.h"
#include "support/test_main.h"

#include <QTest>

using namespace hobel::proto;

namespace {

QByteArray request(const QByteArray& params) {
    return "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"ping\",\"params\":" + params + '}';
}

QString codeOf(const std::variant<Request, BadRequest>& read) {
    const auto* bad = std::get_if<BadRequest>(&read);
    return bad ? bad->error.code() : QString();
}

} // namespace

// Apart from tst_proto, and run one case at a time (see tests/CMakeLists.txt), because each
// case takes up to a minute under the sanitizers.
class TestProtoLarge : public QObject {
    Q_OBJECT

private slots:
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
        for (qint64 i = 0; members.size() < kLargestMessage - 100; ++i)
            members += '"' + QByteArray::number(i * 7919 % 1000003) + "x" + QByteArray::number(i) +
                       "\":0,";
        members.back() = '}';
        QBENCHMARK_ONCE {
            QCOMPARE(codeOf(readRequest(request(members), 4)), QString());
        }
    }
};

HOBEL_TEST_MAIN(TestProtoLarge)
#include "tst_proto_large.moc"
