// SPDX-License-Identifier: EUPL-1.2
#include "io/inflate.h"
#include "io/zip.h"
#include "support/test_main.h"

#include <QBuffer>
#include <QDir>
#include <QFile>

#include <algorithm>
#include <functional>
#include <random>
#include <vector>

using namespace hobel::io;

namespace {

QByteArray little(quint64 value, int bytes) {
    QByteArray result;
    for (; bytes > 0; --bytes, value >>= 8)
        result.append(char(quint8(value)));
    return result;
}

// One header, with every field open to lies.
struct Header {
    quint32 signature = 0;
    quint16 flags = 0;
    quint16 method = 0;
    quint32 crc = 0;
    quint32 packed = 0;
    quint32 size = 0;
    QByteArray name;
    QByteArray extra;
};

struct Item {
    Header local, central;
    QByteArray data;
    QByteArray before; // unused bytes before the local header
    QByteArray comment;
    quint16 disk = 0;
    quint32 attributes = 0;
    qint64 offsetError = 0;

    // Applies the same change to both headers.
    Item& both(const std::function<void(Header&)>& change) {
        change(local);
        change(central);
        return *this;
    }
};

Item item(const QByteArray& name, const QByteArray& bytes) {
    Header header{0, 0, 0, crc32(bytes), quint32(bytes.size()), quint32(bytes.size()), name, {}};
    Item made{header, header, bytes, {}, {}, 0, 0, 0};
    made.local.signature = 0x04034b50;
    made.central.signature = 0x02014b50;
    return made;
}

// qCompress puts 6 bytes before the raw stream and 4 after it. It has no stream for no
// bytes, so that one is by hand: a last block with fixed codes and nothing but its end.
Item deflated(const QByteArray& name, const QByteArray& bytes) {
    Item made = item(name, bytes);
    const QByteArray packed = qCompress(bytes);
    made.data = bytes.isEmpty() ? QByteArray("\x03\0", 2) : packed.sliced(6, packed.size() - 10);
    made.both([&](Header& header) {
        header.method = 8;
        header.packed = quint32(made.data.size());
    });
    return made;
}

struct Archive {
    std::vector<Item> items;
    QByteArray gap; // between the last entry and the directory
    QByteArray afterDirectory;
    QByteArray comment;
    quint16 disk = 0, directoryDisk = 0;
    int countError = 0, countHereError = 0;
    int directorySizeError = 0, directoryStartError = 0;
    int commentSizeError = 0;
    bool directoryReversed = false; // the entries lie in the file as in `items`

    QByteArray bytes() const {
        QByteArray result;
        QByteArray directory;
        for (const Item& entry : items) {
            result += entry.before;
            const auto offset = quint64(result.size() + entry.offsetError);
            const auto shared = [](const Header& header) {
                return little(header.flags, 2) + little(header.method, 2) + little(0, 4) +
                       little(header.crc, 4) + little(header.packed, 4) + little(header.size, 4) +
                       little(quint64(header.name.size()), 2) +
                       little(quint64(header.extra.size()), 2);
            };
            result += little(entry.local.signature, 4) + little(20, 2) + shared(entry.local) +
                      entry.local.name + entry.local.extra + entry.data;
            const QByteArray inDirectory =
                little(entry.central.signature, 4) + little(20, 2) + little(20, 2) +
                shared(entry.central) + little(quint64(entry.comment.size()), 2) +
                little(entry.disk, 2) + little(0, 2) + little(entry.attributes, 4) +
                little(offset, 4) + entry.central.name + entry.central.extra + entry.comment;
            directory = directoryReversed ? inDirectory + directory : directory + inDirectory;
        }
        result += gap;
        const qint64 start = result.size();
        const auto count = qint64(items.size()) + countError;
        result += directory + afterDirectory;
        result += little(0x06054b50, 4) + little(disk, 2) + little(directoryDisk, 2) +
                  little(quint64(count + countHereError), 2) + little(quint64(count), 2) +
                  little(quint64(directory.size() + directorySizeError), 4) +
                  little(quint64(start + directoryStartError), 4) +
                  little(quint64(comment.size() + commentSizeError), 2) + comment;
        return result;
    }
};

Archive two() {
    return {{item("mimetype", "abc"), deflated("a/b.json", "{\"a\":[1,1,1,1,1,1,1,1,1]}")},
            {},
            {},
            {},
            0,
            0,
            0,
            0,
            0,
            0,
            0};
}

const std::vector<ZipEntry> kTwo = {{QStringLiteral("mimetype"), "abc"},
                                    {QStringLiteral("a/b.json"), "{\"a\":[1,1,1,1,1,1,1,1,1]}"}};

QString codeOf(const Unzipped& result) {
    return result.error ? result.error->code : QString();
}

// A default error if there is none, so that a comparison fails instead of reading nothing.
FileError errorOf(const Unzipped& result) {
    return result.error.value_or(FileError());
}

// An extra field: its id, its size and that many bytes.
QByteArray extra(quint16 id, const QByteArray& bytes) {
    return little(id, 2) + little(quint64(bytes.size()), 2) + bytes;
}

QByteArray read(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

const QDir kData(QStringLiteral(HOBEL_TEST_DATA));

std::vector<ZipEntry> example() {
    std::vector<ZipEntry> entries;
    for (const char* name : {"mimetype", "manifest.json", "project.json", "sheets/s1/sheet.json",
                             "sheets/s1/vectors.svg"}) {
        const QString path = QString::fromLatin1(name);
        entries.push_back({path, read(kData.filePath(QStringLiteral("hbl-example/") + path))});
    }
    return entries;
}

QByteArray written(const std::vector<ZipEntry>& entries) {
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    const auto error = writeZip(buffer, entries);
    return error ? QByteArray("refused: ") + error->code.toLatin1() : buffer.data();
}

// Takes only some bytes at a time, and fails after `room`.
class SmallDevice : public QIODevice {
public:
    explicit SmallDevice(qint64 room, qint64 whenFull = -1) : m_room(room), m_whenFull(whenFull) {
        open(QIODevice::WriteOnly | Unbuffered);
    }
    QByteArray taken;

protected:
    qint64 readData(char*, qint64) override { return -1; }
    qint64 writeData(const char* data, qint64 size) override {
        const qint64 step = std::min({size, qint64(7), m_room - taken.size()});
        if (step <= 0)
            return m_whenFull;
        taken.append(data, step);
        return step;
    }

private:
    qint64 m_room;
    qint64 m_whenFull;
};

} // namespace

class TestZip : public QObject {
    Q_OBJECT

private slots:
    void layout() {
        // By hand from APPNOTE.TXT. The checksum is from Python's zlib.
        const QByteArray expected =
            QByteArray::fromHex("504b0304"
                                "1400"
                                "0008"
                                "0000"
                                "0000"
                                "2100"
                                "5e0091e2"
                                "16000000"
                                "16000000"
                                "0800"
                                "0000"
                                "6d696d6574797065"
                                "6170706c69636174696f6e2f782d686f62656c63616d"
                                "504b0102"
                                "1400"
                                "1400"
                                "0008"
                                "0000"
                                "0000"
                                "2100"
                                "5e0091e2"
                                "16000000"
                                "16000000"
                                "0800"
                                "0000"
                                "0000"
                                "0000"
                                "0000"
                                "00000000"
                                "00000000"
                                "6d696d6574797065"
                                "504b0506"
                                "0000"
                                "0000"
                                "0100"
                                "0100"
                                "36000000"
                                "3c000000"
                                "0000");
        QCOMPARE(written({{QStringLiteral("mimetype"), "application/x-hobelcam"}}), expected);
    }

    void writesTheExample() {
        const std::vector<ZipEntry> entries = example();
        QCOMPARE(entries.front().bytes, QByteArray("application/x-hobelcam"));
        const QByteArray archive = written(entries);
        qint64 size = kZipFixedSize;
        for (const ZipEntry& entry : entries)
            size += zipEntrySize(entry.name.toUtf8().size(), entry.bytes.size());
        QCOMPARE(archive.size(), size);
        const Unzipped back = readZip(archive);
        QCOMPARE(codeOf(back), QString());
        QCOMPARE(back.entries, entries);
        QCOMPARE(written(back.entries), archive);
    }

    // The example packed again. The task file names the programs.
    void otherPrograms_data() {
        QTest::addColumn<QString>("file");
        const QStringList files = QDir(kData.filePath(QStringLiteral("zip")))
                                      .entryList({QStringLiteral("*.hbl")}, QDir::Files);
        QCOMPARE_GE(files.size(), 11);
        for (const QString& file : files)
            QTest::newRow(qPrintable(file)) << file;
    }
    void otherPrograms() {
        QFETCH(const QString, file);
        Unzipped result = readZip(read(kData.filePath(QStringLiteral("zip/") + file)));
        QCOMPARE(codeOf(result), QString());
        const auto added = std::erase_if(result.entries, [](const ZipEntry& entry) {
            return entry.name == QLatin1String("META-INF/MANIFEST.MF");
        });
        QCOMPARE(added, file == QLatin1String("jar-manifest.hbl") ? 1U : 0U);
        std::vector<ZipEntry> expected = example();
        const auto byName = [](const ZipEntry& a, const ZipEntry& b) { return a.name < b.name; };
        std::sort(expected.begin(), expected.end(), byName);
        std::sort(result.entries.begin(), result.entries.end(), byName);
        QCOMPARE(result.entries, expected);
    }

    void accepts_data() {
        QTest::addColumn<QByteArray>("archive");
        QTest::addColumn<std::vector<ZipEntry>>("entries");
        const auto row = [](const char* name, const std::function<void(Archive&)>& change,
                            const std::vector<ZipEntry>& entries = kTwo) {
            Archive archive = two();
            change(archive);
            QTest::newRow(name) << archive.bytes() << entries;
        };
        row("as it is", [](Archive&) {});
        row("empty", [](Archive& a) { a.items.clear(); }, {});
        row("all known flags", [](Archive& a) {
            a.items[1].both([](Header& h) { h.flags = 1 << 1 | 1 << 2 | 1 << 11; });
        });
        row("extra fields and comments", [](Archive& a) {
            a.items[0].local.extra = extra(0x5455, "abcde");
            a.items[0].central.extra = extra(0x7875, "ab") + extra(0x5455, "");
            a.items[0].comment = "a comment";
            a.comment = "another";
        });
        row("an extra field that does not fit", [](Archive& a) {
            a.items[0].central.extra = little(0x5455, 2) + little(99, 2) + "ab";
            a.items[0].local.extra = "abc";
        });
        row("the zip64 id inside another extra field",
            [](Archive& a) { a.items[0].local.extra = extra(0x5455, extra(1, "12345678")); });
        row("unused bytes", [](Archive& a) {
            a.items[1].before = "unused";
            a.gap = "unused too";
        });
        row("a descriptor, local fields empty", [](Archive& a) {
            a.items[1].both([](Header& h) { h.flags = 1 << 3; });
            a.items[1].local.crc = a.items[1].local.packed = a.items[1].local.size = 0;
            a.gap = little(0x08074b50, 4) + "wrong bytes!";
        });
        row("a descriptor, local fields wrong", [](Archive& a) {
            a.items[1].local.flags = 1 << 3;
            a.items[1].local.crc = a.items[1].local.size = 0xFFFFFFFF;
            a.items[1].local.packed = 0xFFFFFFFF;
        });
        row("directory entries", [](Archive& a) {
            a.items.insert(a.items.begin(), item("a/", ""));
            a.items.push_back(deflated("empty/", ""));
        });
        row("a directory by its attributes", [](Archive& a) {
            a.items.push_back(item("a/", ""));
            a.items.back().attributes = 040755U << 16 | 0x10;
        });
        row("Unix and DOS files", [](Archive& a) {
            a.items[0].attributes = 0100644U << 16;
            a.items[1].attributes = 0x20;
        });
        row("./ before all", [](Archive& a) {
            for (Item& entry : a.items)
                entry.both([](Header& h) { h.name.prepend("./"); });
        });
        row("./ before all, and itself", [](Archive& a) {
            for (Item& entry : a.items)
                entry.both([](Header& h) { h.name.prepend("./"); });
            a.items.insert(a.items.begin() + 1, item("./", ""));
        });
        row("./ itself among other names", [](Archive& a) { a.items.push_back(item("./", "")); });
        row("./ itself first", [](Archive& a) { a.items.insert(a.items.begin(), item("./", "")); });
        row("nothing but ./", [](Archive& a) { a.items = {deflated("./", "")}; }, {});
        row("the entries in another order", [](Archive& a) { std::swap(a.items[0], a.items[1]); },
            {kTwo[1], kTwo[0]});
        // The second in the directory lies first in the file.
        row("the directory in another order", [](Archive& a) { a.directoryReversed = true; },
            {kTwo[1], kTwo[0]});
        row("the longest comment", [](Archive& a) { a.comment = QByteArray(65535, 'c'); });
        row("UTF-8 names",
            [](Archive& a) {
                a.items[0].both([](Header& h) {
                    h.flags = 1 << 11;
                    h.name = "\xEF\xBB\xBFl\xC4\x97ntyn\xC4\x97 \xF0\x9F\x98\x80";
                });
            },
            {{QStringLiteral(u"\uFEFFl\u0117ntyn\u0117 \U0001F600"), "abc"}, kTwo[1]});
        row("names that differ in case",
            [](Archive& a) { a.items.push_back(item("MimeType", "x")); },
            {kTwo[0], kTwo[1], {QStringLiteral("MimeType"), "x"}});
        const QByteArray longest = QByteArray(256, 'a') + '/' + QByteArray(255, 'b');
        row("the longest name", [&](Archive& a) { a.items.push_back(item(longest, "x")); },
            {kTwo[0], kTwo[1], {QString::fromLatin1(longest), "x"}});
        row("the longest name as a directory",
            [&](Archive& a) { a.items.push_back(item(longest + '/', "")); });
        row("16 parts",
            [](Archive& a) { a.items.push_back(item("1/2/3/4/5/6/7/8/9/a/b/c/d/e/f/g/", "")); });
        // The comment itself looks like the end of an archive, but does not end the file.
        row("an end record in the comment",
            [](Archive& a) { a.comment = little(0x06054b50, 4) + QByteArray(18, '\1'); });
    }
    void accepts() {
        QFETCH(const QByteArray, archive);
        const Unzipped result = readZip(archive);
        QVERIFY2(!result.error, result.error ? qPrintable(result.error->message) : "");
        QTEST(result.entries, "entries");
    }

    void refuses_data() {
        QTest::addColumn<QByteArray>("archive");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("entry");
        const auto row = [](const char* name, const char* code, const char* entry,
                            const std::function<void(Archive&)>& change) {
            Archive archive = two();
            change(archive);
            QTest::newRow(name) << archive.bytes() << QString::fromLatin1(code)
                                << QString::fromUtf8(entry);
        };
        QTest::newRow("nothing") << QByteArray() << QStringLiteral("not_zip") << QString();
        QTest::newRow("text") << QByteArray(1000, 'x') << QStringLiteral("not_zip") << QString();
        row("a byte after the end", "not_zip", "", [](Archive& a) {
            a.comment = "x";
            a.commentSizeError = -1;
        });
        row("a comment that is cut", "not_zip", "", [](Archive& a) { a.commentSizeError = 1; });
        // The end record in the comment ends the file, so it counts, and nothing before it.
        row("a second end record", "damaged", "",
            [](Archive& a) { a.comment = Archive{{}, {}, {}, {}, 0, 0, 0, 0, 0, 0, 0}.bytes(); });
        row("in two parts", "unsupported", "", [](Archive& a) { a.disk = 1; });
        row("the directory in another part", "unsupported", "",
            [](Archive& a) { a.directoryDisk = 1; });
        row("some entries in another part", "unsupported", "",
            [](Archive& a) { a.countHereError = -1; });
        row("an entry in another part", "unsupported", "a/b.json",
            [](Archive& a) { a.items[1].disk = 1; });
        row("one entry more than counted", "damaged", "", [](Archive& a) { a.countError = -1; });
        row("one entry fewer than counted", "damaged", "", [](Archive& a) { a.countError = 1; });
        row("directory size", "damaged", "", [](Archive& a) { a.directorySizeError = -1; });
        row("directory start", "damaged", "", [](Archive& a) { a.directoryStartError = 1; });
        row("directory start and size", "damaged", "", [](Archive& a) {
            a.gap = "x";
            a.directoryStartError = -1;
            a.directorySizeError = 1;
        });
        row("bytes after the directory", "damaged", "", [](Archive& a) { a.afterDirectory = "x"; });
        row("zip64 locator", "unsupported", "",
            [](Archive& a) { a.afterDirectory = little(0x07064b50, 4) + QByteArray(16, '\0'); });
        row("central signature", "damaged", "",
            [](Archive& a) { a.items[1].central.signature ^= 1; });
        row("local signature", "damaged", "a/b.json",
            [](Archive& a) { a.items[1].local.signature ^= 1; });

        const auto header = [&](const char* name, const char* code, int which,
                                const std::function<void(Header&)>& change) {
            row(name, code, "a/b.json", [&](Archive& a) {
                if (which != 1)
                    change(a.items[1].local);
                if (which != 0)
                    change(a.items[1].central);
            });
        };
        for (const int bit : {0, 4, 5, 6, 7, 8, 9, 10, 12, 13, 14, 15}) {
            for (const int which : {0, 1, 2}) {
                const QByteArray name =
                    "flag " + QByteArray::number(bit) + " in header " + QByteArray::number(which);
                header(name.constData(), "unsupported", which,
                       [&](Header& h) { h.flags = quint16(1U << bit); });
            }
        }
        for (const int method : {1, 6, 9, 12, 14, 93, 99}) {
            const QByteArray name = "method " + QByteArray::number(method);
            header(name.constData(), "unsupported", 2,
                   [&](Header& h) { h.method = quint16(method); });
        }
        header("zip64 field, local", "unsupported", 0,
               [](Header& h) { h.extra = extra(0x5455, "abc") + extra(1, ""); });
        header("zip64 field, central", "unsupported", 1,
               [](Header& h) { h.extra = extra(1, "12345678"); });
        header("methods differ", "damaged", 0, [](Header& h) { h.method = 0; });
        header("checksums differ", "damaged", 0, [](Header& h) { h.crc ^= 1; });
        header("packed sizes differ", "damaged", 0, [](Header& h) { h.packed ^= 1; });
        header("sizes differ", "damaged", 0, [](Header& h) { h.size ^= 1; });
        header("names differ", "damaged", 0, [](Header& h) { h.name = "a/b.JSON"; });
        header("wrong checksum", "damaged", 2, [](Header& h) { h.crc ^= 1; });
        header("larger than declared", "damaged", 2, [](Header& h) { --h.size; });
        header("smaller than declared", "damaged", 2, [](Header& h) { ++h.size; });
        header("compressed data cut", "damaged", 2, [](Header& h) { --h.packed; });
        header("past the directory", "damaged", 2, [](Header& h) { ++h.packed; });
        // Its last four bytes would be the signature the directory starts with.
        row("a stored entry that reaches into the directory", "damaged", "last", [](Archive& a) {
            Item last = item("last", "xPK\x01\x02");
            last.data = "x";
            a.items.push_back(last);
        });
        row("bytes after the compressed data", "damaged", "a/b.json", [](Archive& a) {
            a.items[1].data += 'x';
            a.items[1].both([](Header& h) { ++h.packed; });
        });
        row("invalid compressed data", "damaged", "a/b.json",
            [](Archive& a) { a.items[1].data[0] = '\x07'; });
        row("stored with two sizes", "damaged", "mimetype",
            [](Archive& a) { a.items[0].both([](Header& h) { h.size = 2; }); });
        row("a stored byte changed", "damaged", "mimetype",
            [](Archive& a) { a.items[0].data[1] = 'x'; });

        row("bytes before the first entry", "damaged", "mimetype",
            [](Archive& a) { a.items[0].before = "x"; });
        row("the same bytes twice", "damaged", "mimetype", [](Archive& a) {
            a.items[1] = a.items[0];
            a.items[1].offsetError = -qint64(30 + 8 + 3);
        });
        row("an entry inside another", "damaged", "in", [](Archive& a) {
            Item inner = item("in", "x");
            const QByteArray hidden =
                Archive{{inner}, {}, {}, {}, 0, 0, 0, 0, 0, 0, 0}.bytes().first(33);
            a.items = {item("out", hidden), inner};
            a.items[1].offsetError = -33; // the copy inside "out"
        });
        // The last byte of "out" would be the first of the header of "in".
        row("an entry that overlaps by one byte", "damaged", "in", [](Archive& a) {
            Item out = item("out", "xP");
            out.data = "x";
            a.items = {out, item("in", "y")};
        });
        row("offset past the end", "damaged", "a/b.json",
            [](Archive& a) { a.items[1].offsetError = 1 << 20; });
        row("offset in the directory", "damaged", "a/b.json",
            [](Archive& a) { a.items[1].offsetError = a.items[1].data.size() + 30; });

        const auto named = [&](const char* title, const QByteArray& name, quint16 flags = 1 << 11) {
            Archive archive = two();
            archive.items.push_back(item(name, ""));
            archive.items.back().both([&](Header& h) { h.flags = flags; });
            QTest::newRow(title) << archive.bytes() << QStringLiteral("unsafe_name")
                                 << QString::fromUtf8(name);
        };
        named("no name", "");
        named("absolute", "/a");
        named("only a slash", "/");
        named("backslash", "a\\b");
        named("drive", "c:a");
        named("parent", "../a");
        named("parent inside", "a/../b");
        named("two dots in a name", "a..b");
        named("dot part", "a/./b");
        named("dot at the end", "a/.");
        named("empty part", "a//b");
        named("two slashes at the end", "a//");
        named("line feed", "a\nb");
        named("nul", QByteArray("a\0b", 3));
        named("delete", "a\x7F");
        named("C1 control", "a\xC2\x85");
        named("513 bytes", QByteArray(513, 'a'));
        named("513 bytes, fewer letters", QByteArray("\xC4\x97").repeated(256) + "a");
        named("17 parts", "1/2/3/4/5/6/7/8/9/a/b/c/d/e/f/g/h");
        named("17 parts of a directory", "1/2/3/4/5/6/7/8/9/a/b/c/d/e/f/g/h/");
        named("not ASCII, not marked", "\xC4\x97", 0);
        named("not UTF-8", "a\xC4");
        named("overlong UTF-8", "a\xC0\xAF");
        named("a surrogate", "a\xED\xA0\x80");
        row("some with ./", "unsafe_name", "",
            [](Archive& a) { a.items.push_back(item("./a", "")); });
        row("./././", "unsafe_name", "././a", [](Archive& a) { a.items = {item("././a", "")}; });
        row("not marked in the local header", "unsafe_name", "\xC4\x97", [](Archive& a) {
            a.items = {item("\xC4\x97", "")};
            a.items[0].central.flags = 1 << 11;
        });

        const auto twice = [&](const char* title, const QByteArray& name) {
            row(title, "damaged", "a/b.json",
                [&](Archive& a) { a.items.push_back(item(name, "")); });
        };
        twice("a name twice", "a/b.json");
        twice("a file and a directory", "a/b.json/");
        row("a name twice after ./", "damaged", "a",
            [](Archive& a) { a.items = {item("./a", "x"), item("./a/", "")}; });
        row("./ itself twice", "damaged", "./", [](Archive& a) {
            a.items.push_back(item("./", ""));
            a.items.push_back(item("./", ""));
        });
        row("a directory with contents", "damaged", "a/",
            [](Archive& a) { a.items.push_back(item("a/", "x")); });
        for (const quint32 type : {0120000U, 0010000U, 0020000U, 0060000U, 0140000U, 0040000U}) {
            const QByteArray name = "file type " + QByteArray::number(type, 8);
            row(name.constData(), "unsupported", "a/b.json",
                [&](Archive& a) { a.items[1].attributes = (type | 0644U) << 16; });
        }
        row("a DOS directory without a slash", "unsupported", "a/b.json",
            [](Archive& a) { a.items[1].attributes = 0x10; });
        row("a link with a slash", "unsupported", "a/", [](Archive& a) {
            a.items.push_back(item("a/", ""));
            a.items.back().attributes = 0120777U << 16;
        });
    }
    void refuses() {
        QFETCH(const QByteArray, archive);
        const Unzipped result = readZip(archive);
        QVERIFY(result.error.has_value());
        QTEST(result.error->code, "code");
        QTEST(result.error->entry, "entry");
        QVERIFY(result.entries.empty());
        QVERIFY(!result.error->message.isEmpty());
    }

    // "./" is dropped, but its data has to be valid like that of any other directory.
    void dataOfTheDroppedDirectory_data() {
        QTest::addColumn<QByteArray>("name");
        QTest::addColumn<int>("fault");
        for (const char* name : {"a/", "./"}) {
            for (int fault = 0; fault < 4; ++fault)
                QTest::addRow("%s %d", name, fault) << QByteArray(name) << fault;
        }
    }
    void dataOfTheDroppedDirectory() {
        QFETCH(const QByteArray, name);
        QFETCH(const int, fault);
        Item directory = fault == 0 || fault == 1 ? item(name, "") : deflated(name, "");
        if (fault == 0) // stored, 6 bytes, and none declared unpacked
            directory.data = "hidden";
        else if (fault == 2) // no DEFLATE stream
            directory.data = "\xFF\xFF";
        else if (fault == 3) // bytes after the stream
            directory.data += "hidden";
        directory.both([&](Header& h) {
            h.packed = quint32(directory.data.size());
            h.crc = fault == 1 ? 0x12345678 : 0;
        });
        Archive archive = two();
        archive.items.push_back(directory);
        const Unzipped result = readZip(archive.bytes());
        QCOMPARE(codeOf(result), QStringLiteral("damaged"));
    }

    // At each limit, and one below what is there.
    void limits() {
        const QByteArray archive = two().bytes();
        const qint64 json = kTwo[1].bytes.size();
        QBuffer sink;
        sink.open(QIODevice::WriteOnly);
        const qint64 canonical = written(kTwo).size();

        struct Case {
            qint64 ZipLimits::* member;
            qint64 read, write;
            const char* entry;
        };
        for (const Case& one :
             {Case{&ZipLimits::archive, archive.size(), canonical, ""},
              Case{&ZipLimits::entries, 2, 2, ""}, Case{&ZipLimits::entry, json, json, "a/b.json"},
              Case{&ZipLimits::total, json + 3, json + 3, ""}}) {
            for (const bool writing : {false, true}) {
                const qint64 measured = writing ? one.write : one.read;
                const auto run = [&](const ZipLimits& limits) {
                    return writing ? writeZip(sink, kTwo, limits) : readZip(archive, limits).error;
                };
                ZipLimits limits;
                limits.*one.member = measured;
                QVERIFY(!run(limits));
                limits.*one.member = measured - 1;
                sink.buffer().clear();
                sink.seek(0);
                const auto error = run(limits);
                QVERIFY(error.has_value());
                QCOMPARE(error->code, QStringLiteral("limit"));
                QCOMPARE(error->measured, measured);
                QCOMPARE(error->allowed, measured - 1);
                QCOMPARE(error->entry, QString::fromLatin1(one.entry));
                QVERIFY(sink.buffer().isEmpty());
            }
        }

        ZipLimits limits;
        limits.forEntry = [&](const QString& name) -> std::optional<qint64> {
            return name.endsWith(QLatin1String(".json")) ? std::optional(json - 1) : std::nullopt;
        };
        QCOMPARE(errorOf(readZip(archive, limits)).entry, QStringLiteral("a/b.json"));
        QCOMPARE(writeZip(sink, kTwo, limits).value_or(FileError()).allowed, json - 1);
        limits.forEntry = [](const QString&) { return std::optional(qint64(1) << 40); };
        limits.entry = json - 1; // still holds
        QCOMPARE(errorOf(readZip(archive, limits)).allowed, json - 1);
    }

    void formatLimits() {
        const ZipLimits limits;
        QCOMPARE(limits.archive, 536870912);
        QCOMPARE(limits.entries, 4096);
        QCOMPARE(limits.entry, 134217728);
        QCOMPARE(limits.total, 536870912);
        // Directory entries count, and nothing is taken on the word of a header.
        Archive many;
        for (int i = 0; i < 4096; ++i)
            many.items.push_back(item(QByteArray::number(i) + '/', ""));
        QCOMPARE(codeOf(readZip(many.bytes())), QString());
        many.items.push_back(item("one more/", ""));
        QCOMPARE(errorOf(readZip(many.bytes())).measured, 4097);

        Archive large = two();
        large.items[1].both([](Header& h) { h.size = 134217729; });
        QCOMPARE(errorOf(readZip(large.bytes())).measured, 134217729);
        // Five entries that say 128 MiB each are refused before one of them is unpacked.
        large = two();
        large.items.clear();
        for (int i = 0; i < 5; ++i) {
            large.items.push_back(deflated(QByteArray::number(i), "x"));
            large.items.back().both([](Header& h) { h.size = 134217728; });
        }
        QCOMPARE(errorOf(readZip(large.bytes())).measured, qint64(5) * 134217728);
    }

    void writerRefuses_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("empty") << QString();
        QTest::newRow("directory") << QStringLiteral("a/");
        QTest::newRow("absolute") << QStringLiteral("/a");
        QTest::newRow("parent") << QStringLiteral("a/../b");
        QTest::newRow("dot") << QStringLiteral("./a");
        QTest::newRow("backslash") << QStringLiteral("a\\b");
        QTest::newRow("control") << QStringLiteral("a\tb");
        QTest::newRow("surrogate") << QString(QChar(0xD800));
        QTest::newRow("twice") << QStringLiteral("mimetype");
        QTest::newRow("long") << QString(257, QChar(0x117));
    }
    void writerRefuses() {
        QFETCH(const QString, name);
        QCOMPARE(written({{QStringLiteral("mimetype"), "x"}, {name, "y"}}),
                 QByteArray("refused: unsafe_name"));
    }

    void failedWrites() {
        const QByteArray whole = written(kTwo);
        for (qint64 room = 0; room <= whole.size(); ++room) {
            SmallDevice device(room);
            const auto error = writeZip(device, kTwo);
            QCOMPARE(device.taken, whole.first(room));
            QCOMPARE(error ? error->code : QString(),
                     room == whole.size() ? QString() : QStringLiteral("write_failed"));
        }
        // Some devices take nothing without calling it an error.
        SmallDevice stuck(50, 0);
        QCOMPARE(writeZip(stuck, kTwo).value_or(FileError()).code, QStringLiteral("write_failed"));
    }

    // Every cut is refused, and damage is refused or changes nothing that matters.
    void damage() {
        const QByteArray whole = two().bytes();
        for (qsizetype size = 0; size < whole.size(); ++size)
            QVERIFY(readZip(QByteArrayView(whole).first(size)).error);

        std::mt19937 random(20261222);
        ZipLimits limits;
        limits.archive = 1 << 16;
        limits.entry = limits.total = 1 << 12;
        int accepted = 0;
        const QStringList files = QDir(kData.filePath(QStringLiteral("zip")))
                                      .entryList({QStringLiteral("*.hbl")}, QDir::Files);
        for (const QString& file : files) {
            const QByteArray original = read(kData.filePath(QStringLiteral("zip/") + file));
            for (int round = 0; round < 1000; ++round) {
                QByteArray bytes = original;
                for (auto changes = 1 + random() % 3; changes > 0; --changes) {
                    // Half of them near the end, where the directory is.
                    const auto size = std::uint_fast32_t(bytes.size());
                    const auto range =
                        random() % 2 == 0 ? size : std::min<std::uint_fast32_t>(size, 700);
                    const auto at = qsizetype(size - 1 - random() % range);
                    bytes[at] = random() % 2 == 0 ? char(quint8(random() % 256))
                                                  : char(quint8(bytes[at]) ^ (1U << random() % 8));
                }
                const Unzipped result = readZip(bytes, limits);
                if (result.error) {
                    QVERIFY(result.entries.empty());
                    continue;
                }
                ++accepted;
                // Whatever is accepted can be written, and read again.
                const Unzipped again = readZip(written(result.entries));
                QVERIFY(!again.error);
                QCOMPARE(again.entries, result.entries);
            }
        }
        QVERIFY(accepted > 0);
    }
};

HOBEL_TEST_MAIN(TestZip)
#include "tst_zip.moc"
