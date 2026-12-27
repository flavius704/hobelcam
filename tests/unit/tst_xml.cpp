// SPDX-License-Identifier: EUPL-1.2
#include "io/xml.h"
#include "support/test_main.h"

#include <QTest>

#include <random>

using namespace hobel::io;
using Token = XmlReader::Token;

namespace {

// One word for every token, with all that the reader says about it.
QString tokens(const QByteArray& text) {
    XmlReader reader(text);
    QStringList words;
    for (Token token = reader.next();; token = reader.next()) {
        const auto element = [&] {
            const QString uri = reader.namespaceUri();
            return (uri.isEmpty() ? QString() : u'{' + uri + u'}') +
                   QString::fromUtf8(reader.name());
        };
        switch (token) {
        case Token::Start:
            words << u'<' + element();
            for (const XmlAttribute& a : reader.attributes()) {
                QString name = QString::fromUtf8(a.name);
                if (!a.namespaceUri.isEmpty())
                    name = u'{' + a.namespaceUri + u'}' + name;
                if (!a.prefix.isEmpty())
                    name = QString::fromUtf8(a.prefix) + u':' + name;
                words << QStringLiteral("%1=[%2]%3")
                             .arg(name, QString::fromUtf8(a.value))
                             .arg(a.size);
            }
            break;
        case Token::End:
            words << u'>' + element();
            break;
        case Token::Finished:
            words << (reader.hadComments() ? QStringLiteral("end, comments")
                                           : QStringLiteral("end"));
            return words.join(u' ');
        case Token::Failed:
            words << QStringLiteral("%1@%2")
                         .arg(reader.error()->code)
                         .arg(reader.error()->offset.value_or(-1));
            return words.join(u' ');
        }
    }
}

QByteArray nested(int depth) {
    QByteArray text;
    for (int i = 0; i < depth; ++i)
        text += "<g>";
    for (int i = 0; i < depth; ++i)
        text += "</g>";
    return text;
}

QByteArray withAttributes(int count) {
    QByteArray text = "<a";
    for (int i = 0; i < count; ++i)
        text += " a" + QByteArray::number(i) + "=\"\"";
    return text + "/>";
}

} // namespace

class TestXml : public QObject {
    Q_OBJECT

private slots:
    void reads_data() {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<QString>("expected");
        const auto row = [](const char* name, const QByteArray& text, const char* expected) {
            QTest::newRow(name) << text << QString::fromUtf8(expected);
        };
        row("empty element", "<a/>", "<a >a end");
        row("empty element with a space", "<a />", "<a >a end");
        row("start and end", "<a>\n  <b></b >\t<c/>\r\n</a>\n", "<a <b >b <c >c >a end");
        row("attributes", "<a b=\"1\" c = '2'\n d=\"it's\"/>", "<a b=[1]1 c=[2]1 d=[it's]4 >a end");
        row("references", "<a b=\"&amp;&lt;&gt;&quot;&apos;&#65;&#x42;&#x1F600;\"/>",
            "<a b=[&<>\"'AB\xF0\x9F\x98\x80]45 >a end");
        row("white space in values", "<a b=\"1\t2\n3\r\n4\r5&#9;&#10;&#13;\"/>",
            "<a b=[1 2 3 4 5\t\n\r]24 >a end");
        row("greater than in a value", "<a b=\">\"/>", "<a b=[>]1 >a end");
        row("other scripts", "<\xC3\xA4 \xD0\xB6=\"\xE2\x82\xAC\"/>",
            "<\xC3\xA4 \xD0\xB6=[\xE2\x82\xAC]3 >\xC3\xA4 end");
        row("comments", "<!-- 1 --><a><!-- <b> - & --></a><!---->", "<a >a end, comments");
        row("declaration", "<?xml version=\"1.0\"?><a/>", "<a >a end");
        row("whole declaration", "<?xml version='1.0' encoding='utf-8' standalone='no' ?>\n<a/>",
            "<a >a end");
        row("default namespace", "<a xmlns=\"u\" b=\"1\"><c/></a>",
            "<{u}a {http://www.w3.org/2000/xmlns/}xmlns=[u]1 b=[1]1 <{u}c >{u}c >{u}a end");
        row("prefixes", "<p:a xmlns:p=\"u\" p:b=\"1\"/>",
            "<{u}a xmlns:{http://www.w3.org/2000/xmlns/}p=[u]1 p:{u}b=[1]1 >{u}a end");
        row("prefix declared after its use", "<a p:b=\"1\" xmlns:p=\"u\"/>",
            "<a p:{u}b=[1]1 xmlns:{http://www.w3.org/2000/xmlns/}p=[u]1 >a end");
        row("the prefix xml", "<a xml:space=\"x\"/>",
            "<a xml:{http://www.w3.org/XML/1998/namespace}space=[x]1 >a end");
        row("same name in two namespaces", "<a b=\"1\" p:b=\"2\" xmlns:p=\"u\"/>",
            "<a b=[1]1 p:{u}b=[2]1 xmlns:{http://www.w3.org/2000/xmlns/}p=[u]1 >a end");
    }
    void reads() {
        QFETCH(QByteArray, text);
        QFETCH(QString, expected);
        QCOMPARE(tokens(text), expected);
    }

    // What a declaration means ends with its element.
    void scopes() {
        QCOMPARE(tokens("<a><b xmlns=\"u\"/><c/></a>"),
                 QStringLiteral("<a <{u}b {http://www.w3.org/2000/xmlns/}xmlns=[u]1 >{u}b <c >c >a "
                                "end"));
        QVERIFY(
            tokens("<a><b xmlns:p=\"u\"/><p:c/></a>").endsWith(QStringLiteral(" invalid_xml@19")));
        QCOMPARE(tokens("<a xmlns=\"u\"><b xmlns=\"\"/></a>"),
                 QStringLiteral("<{u}a {http://www.w3.org/2000/xmlns/}xmlns=[u]1 <b "
                                "{http://www.w3.org/2000/xmlns/}xmlns=[]0 >b >{u}a end"));
    }

    void refuses_data() {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<QString>("code");
        const auto wrong = [](const char* name, const QByteArray& text) {
            QTest::newRow(name) << text << QStringLiteral("invalid_xml");
        };
        const auto unsupported = [](const char* name, const QByteArray& text) {
            QTest::newRow(name) << text << QStringLiteral("unsupported");
        };
        wrong("nothing", "");
        wrong("only a comment", "<!---->");
        wrong("no end", "<a>");
        wrong("no end of the start", "<a b=\"1\"");
        wrong("no end of a value", "<a b=\"1");
        wrong("no end of an end", "<a></a");
        wrong("wrong end", "<a></b>");
        wrong("end of a prefix", "<p:a xmlns:p=\"u\" xmlns:q=\"u\"></q:a>");
        wrong("end alone", "</a>");
        wrong("second root", "<a/><b/>");
        wrong("text before", "x<a/>");
        wrong("text after", "<a/>x");
        wrong("no name", "< a/>");
        wrong("digit first", "<1a/>");
        wrong("attribute without value", "<a b/>");
        wrong("attribute without quotes", "<a b=1/>");
        wrong("attributes without a space", "<a b=\"1\"c=\"2\"/>");
        wrong("attribute twice", "<a b=\"1\" b=\"2\"/>");
        wrong("attribute twice by namespace",
              "<a xmlns:p=\"u\" xmlns:q=\"u\" p:b=\"1\" q:b=\"2\"/>");
        const QByteArray uri(100, 'u');
        wrong("attribute twice by a long namespace",
              "<a xmlns:p=\"" + uri + "\" xmlns:q=\"" + uri + "\" p:b=\"1\" q:b=\"2\"/>");
        wrong("less than in a value", "<a b=\"<\"/>");
        wrong("bare ampersand", "<a b=\"a & b\"/>");
        wrong("reference without end", "<a b=\"&amp\"/>");
        wrong("reference over the end", "<a b=\"&am\" c=\"p;\"/>");
        wrong("unknown entity", "<a b=\"&nbsp;\"/>");
        wrong("reference to NUL", "<a b=\"&#0;\"/>");
        wrong("reference to half a pair", "<a b=\"&#xD800;\"/>");
        wrong("reference beyond Unicode", "<a b=\"&#x110000;\"/>");
        wrong("reference that overflows", "<a b=\"&#x100000041;\"/>");
        wrong("reference without digits", "<a b=\"&#;\"/>");
        wrong("reference with a big X", "<a b=\"&#X41;\"/>");
        wrong("control character", "<a b=\"\x01\"/>");
        wrong("NUL", QByteArray("<a b=\"\0\"/>", 10));
        wrong("noncharacter", "<a b=\"\xEF\xBF\xBF\"/>");
        wrong("not UTF-8", "<a b=\"\xFF\"/>");
        wrong("overlong", "<a b=\"\xC0\x80\"/>");
        wrong("byte order mark", "\xEF\xBB\xBF<a/>");
        wrong("unknown prefix of an element", "<p:a/>");
        wrong("unknown prefix of an attribute", "<a p:b=\"1\"/>");
        wrong("two colons", "<a xmlns:p=\"u\" p:b:c=\"1\"/>");
        wrong("empty prefix", "<:a/>");
        wrong("prefix without a name", "<a xmlns:p=\"u\"><p:/></a>");
        wrong("prefix for nothing", "<a xmlns:p=\"\"/>");
        wrong("declared twice", "<a xmlns:p=\"u\" xmlns:p=\"v\"/>");
        wrong("prefix xmlns declared", "<a xmlns:xmlns=\"u\"/>");
        wrong("prefix xml for something else", "<a xmlns:xml=\"u\"/>");
        wrong("dashes in a comment", "<a><!-- a -- b --></a>");
        wrong("three dashes at the end", "<a><!-- a ---></a>");
        wrong("comment without an end", "<a/><!-- a");
        wrong("comment in an element", "<a <!-- a --> />");
        wrong("declaration without a version", "<?xml encoding=\"UTF-8\"?><a/>");
        wrong("declaration in another order",
              "<?xml version=\"1.0\" standalone=\"yes\" encoding=\"UTF-8\"?><a/>");
        wrong("declaration without an end", "<?xml version=\"1.0\"");
        wrong("declaration with more", "<?xml version=\"1.0\" b=\"1\"?><a/>");
        unsupported("XML 1.1", "<?xml version=\"1.1\"?><a/>");
        unsupported("other encoding", "<?xml version=\"1.0\" encoding=\"latin1\"?><a/>");
        unsupported("text", "<a>x</a>");
        unsupported("reference as text", "<a>&amp;</a>");
        unsupported("CDATA", "<a><![CDATA[x]]></a>");
        unsupported("document type", "<!DOCTYPE a [<!ENTITY b \"c\">]><a/>");
        unsupported("processing instruction", "<a><?b c?></a>");
        unsupported("processing instruction first", "<?xml-stylesheet href=\"a\"?><a/>");
    }
    void refuses() {
        QFETCH(QByteArray, text);
        QFETCH(QString, code);
        XmlReader reader(text);
        Token token = reader.next();
        while (token != Token::Failed && token != Token::Finished)
            token = reader.next();
        QVERIFY(token == Token::Failed);
        QCOMPARE(reader.error()->code, code);
        QVERIFY(reader.error()->offset.value_or(-1) >= 0 && *reader.error()->offset <= text.size());
        QVERIFY(reader.next() == Token::Failed);
    }

    void limits() {
        QVERIFY(tokens(nested(64)).endsWith(QStringLiteral(" end")));
        QVERIFY(tokens(nested(65)).endsWith(QStringLiteral(" limit@192")));
        QVERIFY(tokens(withAttributes(128)).endsWith(QStringLiteral(" end")));
        QVERIFY(tokens(withAttributes(129)).startsWith(QStringLiteral("limit@")));
        const QByteArray most(qsizetype(16) << 20, 'x');
        const QByteArray large = "<a b=\"" + most + "\"/>";
        XmlReader reader(large);
        QVERIFY(reader.next() == Token::Start);
        QCOMPARE(reader.attributes().front().size, qint64(most.size()));
        const QByteArray larger = "<a b=\"" + most + "x\"/>";
        XmlReader refused(larger);
        QVERIFY(refused.next() == Token::Failed);
        QCOMPARE(refused.error()->code, QStringLiteral("limit"));
        QCOMPARE(refused.error()->measured, qint64(most.size()) + 1);
        QCOMPARE(refused.error()->allowed, qint64(most.size()));
    }

    // By the reviewer of M1-43: around the length from which namespaces are kept once.
    void namespacesOfAnyLength() {
        for (const int length : {1, 63, 64, 65, 66, 1000}) {
            const QByteArray uri(length, 'u');
            const auto twice = [&](const QByteArray& text) {
                XmlReader reader(text);
                Token token = reader.next();
                while (token != Token::Failed && token != Token::Finished)
                    token = reader.next();
                return token == Token::Failed;
            };
            const QByteArray p = " xmlns:p=\"" + uri + '"';
            const QByteArray q = " xmlns:q=\"" + uri + '"';
            const QByteArray both = " p:b=\"1\" q:b=\"2\"";
            QVERIFY(twice("<a" + p + q + both + "/>"));
            // Declared by different elements, one of them after the first was closed.
            QVERIFY(twice("<a" + p + "><c" + q + "><d" + both + "/></c></a>"));
            QVERIFY(twice("<a" + p + "><c" + p + "/><c" + q + both + "/></a>"));
            // Written with a reference, which is the same character.
            QVERIFY(twice("<a" + p + " xmlns:q=\"&#117;" + uri.sliced(1) + '"' + both + "/>"));
            // Others of the same length, a longer one, and one hidden by another.
            QVERIFY(!twice("<a" + p + " xmlns:q=\"" + uri.sliced(1) + "v\"" + both + "/>"));
            QVERIFY(!twice("<a" + p + " xmlns:q=\"" + uri + "u\"" + both + "/>"));
            QVERIFY(!twice("<a" + p + q + "><c xmlns:q=\"" + uri + "w\"" + both + "/></a>"));
            QVERIFY(!twice("<a" + p + q + " p:b=\"1\" q:c=\"2\" b=\"3\"/>"));
        }
    }

    // The names of attributes are compared with their namespaces, each with each. Comparing
    // these by their characters would take longer than a test may.
    void longNamespaces() {
        QByteArray declarations;
        QByteArray attributes;
        for (int i = 0; i < 128; ++i) {
            const QByteArray prefix = 'p' + QByteArray::number(i);
            declarations += " xmlns:" + prefix + "=\"" + QByteArray(256 << 10, 'u') +
                            QByteArray::number(1000 + i) + '"';
            attributes += ' ' + prefix + ":a=\"\"";
        }
        const int elements = 5000;
        const QByteArray text =
            "<r" + declarations + '>' + ("<e" + attributes + "/>").repeated(elements) + "</r>";
        XmlReader reader(text);
        int read = 0;
        for (Token token = reader.next(); token != Token::Finished; token = reader.next()) {
            QVERIFY(token != Token::Failed);
            read += token == Token::Start;
        }
        QCOMPARE(read, 1 + elements);
    }

    // Damage ends in an error or in other XML, never in a crash or an endless loop.
    void damage() {
        const QByteArray good =
            "<?xml version=\"1.0\"?><!-- a --><a xmlns=\"u\" xmlns:p=\"v\" p:b=\"&amp;&#x41;\">"
            "<p:c d='1'/><e></e></a>";
        std::mt19937 random(7);
        const QByteArray pieces = "<>/=\"'&;:?!-# ax\n\xC3";
        for (int round = 0; round < 20000; ++round) {
            QByteArray text = good;
            for (int i = 0; i < 1 + round % 4; ++i) {
                const auto at = qsizetype(random() % std::size_t(text.size()));
                const char piece = pieces[qsizetype(random() % std::size_t(pieces.size()))];
                switch (random() % 3) {
                case 0:
                    text[at] = piece;
                    break;
                case 1:
                    text.insert(at, piece);
                    break;
                default:
                    text.remove(at, qsizetype(1 + random() % 5));
                }
            }
            XmlReader reader(text);
            int count = 0;
            for (Token token = reader.next(); token != Token::Failed && token != Token::Finished;
                 token = reader.next())
                QVERIFY(++count < 100);
        }
    }
};

HOBEL_TEST_MAIN(TestXml)
#include "tst_xml.moc"
