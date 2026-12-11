#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTcpSocket>
#include <QtTest>

#include <QPainter>

#include "backend.h"
#include "camerastream.h"
#include "watchdog.h"
#include "modelfetcher.h"
#include "mqttclient.h"
#include "toolpath.h"
#include "theme.h"
#include "remoteview.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

} // namespace

class PrintHudTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void parsesBambuGcode() {
        // A purge line before the first layer, two layers with an outer and
        // an inner wall, relative extrusion, and a travel between them.
        const QByteArray gcode = "M83\nG90\n"
                                 "G1 X0 Y0 Z0.3\nG1 X100 E5 ; purge\n"
                                 "; CHANGE_LAYER\n; Z_HEIGHT: 0.2\nG1 Z0.2\n"
                                 "; FEATURE: Outer wall\nG0 X10 Y10\nG1 X20 Y10 E1\nG1 X20 Y20 E1\n"
                                 "; FEATURE: Inner wall\nG0 X11 Y11\nG1 X19 Y11 E1\n"
                                 "; CHANGE_LAYER\n; Z_HEIGHT: 0.4\nG1 Z0.4\n"
                                 "; FEATURE: Outer wall\nG0 X10 Y10\nG1 X20 Y10 E1\n"
                                 "G1 X25 Y25 E-0.8 ; a retraction draws nothing\n";
        const Toolpath path = parseGcode(gcode);
        QCOMPARE(path.segmentCount(), 4);
        QCOMPARE(path.outer, QVector<bool>({true, true, false, true}));
        QCOMPARE(path.layerTops, QVector<float>({0.2f, 0.4f}));
        QCOMPARE(path.min, QVector3D(10, 10, 0.2f));
        QCOMPARE(path.max, QVector3D(20, 20, 0.4f));
        QCOMPARE(path.topOfLayer(1), 0.2f);
        QVERIFY(path.topOfLayer(0) < path.min.z());
        QVERIFY(path.topOfLayer(3) > path.max.z());
    }

    void parsesArcsAndAbsoluteExtrusion() {
        // A half circle about (10, 0) in absolute E, from G-code without marks,
        // so every extruded move counts and all of it is wall.
        const Toolpath path = parseGcode("G90\nM82\nG92 E0\nG1 X0 Y0 Z0.2\nG3 X20 Y0 I10 J0 E2\n");
        QVERIFY(path.segmentCount() > 10);
        QVERIFY(std::all_of(path.outer.begin(), path.outer.end(), [](bool outer) { return outer; }));
        QVERIFY(qAbs(path.min.y() - (-10)) < 0.05f || qAbs(path.max.y() - 10) < 0.05f);
        QCOMPARE(path.layerTops, QVector<float>({0.2f}));
    }

    void joinsShortMovesWhenTheToolpathIsLarge() {
        const QByteArray gcode = demoGcode();
        const Toolpath full = parseGcode(gcode);
        const Toolpath light = parseGcode(gcode, 20000);
        QVERIFY(light.segmentCount() <= 20000);
        QVERIFY(light.segmentCount() > 5000);
        QCOMPARE(light.layerTops, full.layerTops);
    }

    void demoIsATwistedVase() {
        const Toolpath path = parseGcode(demoGcode());
        QCOMPARE(path.layerTops.size(), 320);
        QVERIFY(qAbs(path.max.z() - 64) < 0.01f);
        // The purge line along the front isn't part of it.
        QVERIFY(path.min.y() > 90);
        QVERIFY(path.outer.contains(true) && path.outer.contains(false));
    }

    void picksThePrintersFile() {
        const QStringList listing{"/Vase.gcode.3mf", "/cache/Bracket v2.gcode.3mf", "/cache/Bracket.gcode.3mf",
                                  "/model/old.3mf", "/timelapse"};
        QCOMPARE(ModelFetcher::pickFile(listing, "Bracket", "/data/Metadata/plate_1.gcode"),
                 QString("/cache/Bracket.gcode.3mf"));
        QCOMPARE(ModelFetcher::pickFile(listing, "", "vase.gcode.3mf"), QString("/Vase.gcode.3mf"));
        QCOMPARE(ModelFetcher::pickFile(listing, "Bracket v", ""), QString("/cache/Bracket v2.gcode.3mf"));
        QVERIFY(ModelFetcher::pickFile(listing, "Gear", "").isEmpty());
        QCOMPARE(ModelFetcher::plateNumber("/data/Metadata/plate_3.gcode"), 3);
        QCOMPARE(ModelFetcher::plateNumber("Vase.gcode.3mf"), 0);
    }

    void mqttPacketsRoundTrip() {
        const QByteArray body(300, 'x');
        QByteArray buffer = MqttClient::packet(0x30, body);
        // 300 needs two bytes of remaining length.
        QCOMPARE(buffer.size(), 1 + 2 + 300);
        QByteArray partial = buffer.left(100);
        quint8 header = 0;
        QByteArray out;
        QVERIFY(!MqttClient::takePacket(partial, &header, &out));
        buffer += MqttClient::packet(0xD0, {});
        QVERIFY(MqttClient::takePacket(buffer, &header, &out));
        QCOMPARE(header, quint8(0x30));
        QCOMPARE(out, body);
        QVERIFY(MqttClient::takePacket(buffer, &header, &out));
        QCOMPARE(header, quint8(0xD0));
        QVERIFY(buffer.isEmpty());
        QCOMPARE(MqttClient::string("bblp"), QByteArray("\0\4bblp", 6));
    }

    void reportsMergeIntoTheState() {
        QTemporaryDir dir;
        Backend backend(dir.filePath("printer.json"));
        backend.applyReport(QJsonDocument::fromJson(R"({"nozzle_temper": 219.6, "nozzle_target_temper": 220,
            "bed_temper": 60, "bed_target_temper": 60, "mc_percent": 42, "layer_num": 12,
            "total_layer_num": 120, "mc_remaining_time": 75, "gcode_state": "RUNNING", "stg_cur": 0})").object());
        // A P1 sends only what changed.
        backend.applyReport(QJsonDocument::fromJson(R"({"nozzle_temper": "221.5", "stg_cur": 4})").object());
        QCOMPARE(backend.nozzleTemp(), 221.5);
        QCOMPARE(backend.bedTemp(), 60.0);
        QCOMPARE(backend.percent(), 42);
        QCOMPARE(backend.layer(), 12);
        QCOMPARE(backend.totalLayers(), 120);
        QCOMPARE(backend.remainingMinutes(), 75);
        QCOMPARE(backend.state(), QString("RUNNING"));
        QCOMPARE(backend.stage(), 4);
        backend.applyReport(QJsonDocument::fromJson(R"({"stg_cur": 255})").object());
        QCOMPARE(backend.stage(), -1);
    }

    void demoFillsTheModelByLayer() {
        QTemporaryDir dir;
        Backend backend(dir.filePath("printer.json"));
        backend.startDemo();
        QCOMPARE(backend.connection(), QString("demo"));
        QTRY_COMPARE(backend.model(), QString("ready"));
        backend.applyReport(QJsonDocument::fromJson(R"({"gcode_state": "RUNNING", "layer_num": 160,
            "total_layer_num": 320})").object());
        QVERIFY(qAbs(backend.fillHeight() - 32) < 0.01);
        QVERIFY(qAbs(backend.layerHeight() - 0.2) < 1e-6);
        backend.applyReport(QJsonDocument::fromJson(R"({"gcode_state": "FINISH"})").object());
        QVERIFY(backend.fillHeight() > backend.modelHeight());
        backend.applyReport(QJsonDocument::fromJson(R"({"gcode_state": "PREPARE"})").object());
        QVERIFY(backend.fillHeight() < 0);
    }

    void waitsForTheJobToDownloadBeforeFetching() {
        QTemporaryDir dir;
        Backend backend(dir.filePath("printer.json"));
        backend.applyReport(QJsonDocument::fromJson(R"({"gcode_state": "PREPARE", "stg_cur": 255,
            "subtask_name": "Bracket", "gcode_file": "Bracket.gcode.3mf", "gcode_file_prepare_percent": "40"})").object());
        QCOMPARE(backend.downloadPercent(), 40);
        QCOMPARE(backend.model(), QString("waiting"));
        backend.applyReport(QJsonDocument::fromJson(R"({"gcode_file_prepare_percent": "99"})").object());
        QCOMPARE(backend.model(), QString("waiting"));
        backend.applyReport(QJsonDocument::fromJson(R"({"gcode_file_prepare_percent": "100", "stg_cur": 2})").object());
        QCOMPARE(backend.downloadPercent(), -1);
        QCOMPARE(backend.model(), QString("loading"));

        // Printing from the card, the count can sit at 0 while the printer
        // heats: that is not a download.
        Backend card(dir.filePath("printer.json"));
        card.applyReport(QJsonDocument::fromJson(R"({"gcode_state": "PREPARE", "stg_cur": 2,
            "subtask_name": "Gear", "gcode_prepare_percent": "0"})").object());
        QCOMPARE(card.downloadPercent(), -1);
        QCOMPARE(card.model(), QString("loading"));
    }

    void savesThePrinterForItsOwnerOnly() {
        QTemporaryDir dir;
        const QString config = dir.filePath("printhud/printer.json");
        {
            Backend backend(config);
            QCOMPARE(backend.connection(), QString("setup"));
            backend.connectPrinter(" 127.0.0.1 ", "01p00a123456789", "12345678");
            QCOMPARE(backend.connection(), QString("connecting"));
        }
        QCOMPARE(QFileInfo(config).permissions() & (QFile::ReadGroup | QFile::ReadOther), QFileDevice::Permissions());
        Backend again(config);
        QCOMPARE(again.host(), QString("127.0.0.1"));
        QCOMPARE(again.serial(), QString("01P00A123456789"));
        QCOMPARE(again.accessCode(), QString("12345678"));
    }

    void remoteViewServesOnlyWithTheToken() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        Backend backend(dir.filePath("printer.json"));
        RemoteView remote(&backend, &theme, dir.filePath("remote.json"));
        QVERIFY(remote.listenOn(QHostAddress::LocalHost, 0));
        QCOMPARE(backend.remoteUrl(), remote.url());
        QVERIFY(remote.url().startsWith("http://127.0.0.1:"));
        QVERIFY(remote.token().size() >= 32);

        // The token is kept (for the owner only) and survives a restart.
        QCOMPARE(QFileInfo(dir.filePath("remote.json")).permissions() & (QFile::ReadGroup | QFile::ReadOther),
                 QFileDevice::Permissions());
        Backend other(dir.filePath("printer2.json"));
        RemoteView again(&other, &theme, dir.filePath("remote.json"));
        QCOMPARE(again.token(), remote.token());

        const QByteArray t = remote.token().toLatin1();
        auto get = [&](const QByteArray &target, const QByteArray &method = "GET") {
            return remote.respond(method + " " + target + " HTTP/1.1\r\nHost: x");
        };
        // No token, a wrong token, or a wrong path all look the same.
        QVERIFY(get("/").startsWith("HTTP/1.1 404"));
        QVERIFY(get("/?t=nope").startsWith("HTTP/1.1 404"));
        QVERIFY(get("/status.json").startsWith("HTTP/1.1 404"));
        QVERIFY(get("/frame.jpg?t=" + t.left(t.size() - 1)).startsWith("HTTP/1.1 404"));
        QVERIFY(get("/?t=" + t + "x").startsWith("HTTP/1.1 404"));
        QVERIFY(get("/elsewhere?t=" + t).startsWith("HTTP/1.1 404"));
        QVERIFY(get("/?t=" + t, "POST").startsWith("HTTP/1.1 405"));
        QVERIFY(remote.respond("garbage").startsWith("HTTP/1.1 400"));

        const QByteArray page = get("/?t=" + t);
        QVERIFY(page.startsWith("HTTP/1.1 200"));
        QVERIFY(page.contains("Content-Type: text/html"));
        QVERIFY(page.contains("Referrer-Policy: no-referrer"));
        QVERIFY(page.contains("View only"));
        QVERIFY(!page.contains(t));                       // the token never appears in the page itself
        QVERIFY(page.contains("--accent:" + theme.accent().name().toLatin1()));   // in the theme's colours

        const QByteArray status = get("/status.json?t=" + t);
        QVERIFY(status.startsWith("HTTP/1.1 200"));
        const QJsonObject json = QJsonDocument::fromJson(status.mid(status.indexOf("\r\n\r\n") + 4)).object();
        QCOMPARE(json.value("watching").toBool(), true);
        QCOMPARE(json.value("light").toBool(), false);
        QCOMPARE(json.value("level").toString(), QString("ok"));
        QCOMPARE(json.value("frameAge").toInt(), -1);
        backend.setWatching(false);
        const QByteArray off = get("/status.json?t=" + t);
        QVERIFY(off.contains("\"watching\":false"));
        // No picture yet is a plain 404; then the latest picture comes as a JPEG no wider than 960 px.
        QVERIFY(get("/frame.jpg?t=" + t).startsWith("HTTP/1.1 404"));
        QImage shot(1280, 720, QImage::Format_RGB32);
        shot.fill(QColor("#336699"));
        backend.takeFrame(shot);
        const QByteArray jpg = get("/frame.jpg?t=" + t);
        QVERIFY(jpg.startsWith("HTTP/1.1 200"));
        QVERIFY(jpg.contains("Content-Type: image/jpeg"));
        const QImage back = QImage::fromData(jpg.mid(jpg.indexOf("\r\n\r\n") + 4), "JPG");
        QCOMPARE(back.width(), 960);
        QVERIFY(qAbs(back.pixelColor(10, 10).blue() - 0x99) < 12);
        QVERIFY(backend.frameAgeMs() >= 0);
        QVERIFY(get("/status.json?t=" + t).contains("\"frameAge\":0"));
        QVERIFY(RemoteView::tokensEqual("abc", "abc"));
        QVERIFY(!RemoteView::tokensEqual("abc", "abd"));
        QVERIFY(!RemoteView::tokensEqual("abc", "ab"));
        QVERIFY(!RemoteView::tokensEqual("", "x"));
    }

    void remoteViewAnswersOverTheNetwork() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        Backend backend(dir.filePath("printer.json"));
        RemoteView remote(&backend, &theme, dir.filePath("remote.json"));
        QVERIFY(remote.listenOn(QHostAddress::LocalHost, 0));
        QTcpSocket socket;
        QByteArray reply;
        connect(&socket, &QTcpSocket::readyRead, this, [&] { reply += socket.readAll(); });
        socket.connectToHost(QHostAddress::LocalHost, remote.port());
        QTRY_COMPARE(socket.state(), QAbstractSocket::ConnectedState);
        socket.write("GET /status.json?t=" + remote.token().toLatin1() + " HTTP/1.1\r\nHost: x\r\n\r\n");
        QTRY_COMPARE(socket.state(), QAbstractSocket::UnconnectedState);      // it answers, then closes
        reply += socket.readAll();
        QVERIFY2(reply.startsWith("HTTP/1.1 200"), reply.constData());
        QVERIFY(reply.contains("\"state\""));
        // Asking for the picture keeps the camera streaming for a while (needs a connected printer to start it).
        QVERIFY(backend.frameAgeMs() < 0);
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void cameraFramesParse() {
        // 80 bytes to log in: the user and the code, each padded to 32.
        const QByteArray auth = CameraStream::authPacket("12345678");
        QCOMPARE(auth.size(), 80);
        QCOMPARE(auth.mid(16, 4), QByteArray("bblp"));
        QCOMPARE(auth.mid(48, 8), QByteArray("12345678"));
        QCOMPARE(quint8(auth[0]), quint8(0x40));

        // A picture behind its header, arriving in pieces, then two at once.
        const QByteArray jpeg = QByteArray("\xff\xd8") + QByteArray(100, 'x') + QByteArray("\xff\xd9");
        QByteArray header(16, '\0');
        header[0] = char(jpeg.size());
        const QByteArray whole = header + jpeg;
        QByteArray buffer = whole.left(50), out;
        bool bad = true;
        QVERIFY(!CameraStream::takeFrame(buffer, &out, &bad));
        QVERIFY(!bad);
        buffer += whole.mid(50) + whole;
        QVERIFY(CameraStream::takeFrame(buffer, &out, &bad));
        QCOMPARE(out, jpeg);
        QVERIFY(CameraStream::takeFrame(buffer, &out, &bad));
        QVERIFY(buffer.isEmpty());

        // Something that isn't a stream is refused, not waited on.
        QByteArray junk(40, 'z');
        QVERIFY(!CameraStream::takeFrame(junk, &out, &bad));
        QVERIFY(bad);
        QByteArray notJpeg = header + QByteArray(jpeg.size(), 'q');
        QVERIFY(!CameraStream::takeFrame(notJpeg, &out, &bad));
        QVERIFY(bad);
    }

    static QJsonObject runningReport(int layer, int percent) {
        return {{"gcode_state", "RUNNING"}, {"layer_num", layer}, {"mc_percent", percent}, {"stg_cur", 0},
                {"nozzle_temper", 220.0}, {"nozzle_target_temper", 220.0}, {"print_error", 0}};
    }

    void watchdogWatchesThePrintersWord() {
        Watchdog dog;
        QSignalSpy alerts(&dog, &Watchdog::alerted);
        qint64 now = 0;
        dog.onStatus(runningReport(1, 1), now);
        QCOMPARE(dog.level(), QString("ok"));

        // A fault code is an alert at once, and only once.
        auto faulty = runningReport(1, 1);
        faulty.insert("print_error", 0x0500C011);
        dog.onStatus(faulty, now += 1000);
        QCOMPARE(dog.level(), QString("alert"));
        QCOMPARE(dog.reason(), QString("error"));
        dog.onStatus(faulty, now += 1000);
        QCOMPARE(alerts.size(), 1);

        // Dismissed, it stays quiet for a while, then may speak again.
        dog.dismiss(now);
        QCOMPARE(dog.level(), QString("ok"));
        auto again = runningReport(1, 1);
        again.insert("print_error", 0x0500C012);
        dog.onStatus(runningReport(1, 1), now += 1000);
        dog.onStatus(again, now += 1000);
        QCOMPARE(dog.level(), QString("alert"));

        // The printer giving up is an alert, and finishing clears everything.
        dog.reset();
        dog.onStatus(runningReport(5, 5), now += 1000);
        dog.onStatus({{"gcode_state", "FAILED"}}, now += 1000);
        QCOMPARE(dog.reason(), QString("failed"));
        dog.onStatus({{"gcode_state", "FINISH"}}, now += 1000);
        QCOMPARE(dog.level(), QString("ok"));

        // A report that has been FAILED since before we looked is old news.
        Watchdog fresh;
        fresh.onStatus({{"gcode_state", "FAILED"}}, 0);
        QCOMPARE(fresh.level(), QString("ok"));
    }

    void watchdogNoticesStallsAndColdNozzles() {
        Watchdog dog;
        qint64 now = 0;
        dog.onStatus(runningReport(10, 20), now);
        // Reports keep coming with nothing moving: watch, then alert.
        for (; now < 14 * 60000; now += 5000)
            dog.tick(now);
        QCOMPARE(dog.level(), QString("ok"));
        for (; now < 16 * 60000; now += 5000)
            dog.tick(now);
        QCOMPARE(dog.level(), QString("watch"));
        QCOMPARE(dog.reason(), QString("stalled"));
        for (; now < 31 * 60000; now += 5000)
            dog.tick(now);
        QCOMPARE(dog.level(), QString("alert"));

        // Moving on, or a filament change, resets the clock.
        Watchdog moving;
        now = 0;
        moving.onStatus(runningReport(10, 20), now);
        for (int i = 0; i < 100; ++i)
            moving.onStatus(runningReport(10 + i / 5, 20 + i / 5), now += 60000);
        QCOMPARE(moving.level(), QString("ok"));
        Watchdog change;
        auto purge = runningReport(10, 20);
        purge.insert("stg_cur", 4);
        change.onStatus(purge, 0);
        for (now = 0; now < 60 * 60000; now += 5000)
            change.tick(now);
        QCOMPARE(change.level(), QString("ok"));

        // A nozzle far below its target for a minute.
        Watchdog cold;
        auto chill = runningReport(10, 20);
        chill.insert("nozzle_temper", 120.0);
        cold.onStatus(chill, 0);
        QCOMPARE(cold.level(), QString("watch"));
        cold.tick(61000);
        QCOMPARE(cold.level(), QString("alert"));
        QCOMPARE(cold.reason(), QString("cold"));

        // Nothing is judged while paused or finished.
        Watchdog paused;
        auto hold = runningReport(10, 20);
        hold.insert("gcode_state", "PAUSE");
        paused.onStatus(hold, 0);
        paused.tick(3 * 60 * 60000);
        QCOMPARE(paused.level(), QString("ok"));
    }

    // A picture with some texture, so changes in it show.
    static QImage scene(int brightness, QRect clutter = {}) {
        QImage image(192, 144, QImage::Format_RGB32);
        image.fill(qRgb(brightness, brightness, brightness));
        QPainter p(&image);
        p.fillRect(QRect(70, 60, 50, 50), QColor(brightness + 90, brightness + 90, brightness + 90));
        if (!clutter.isEmpty())
            p.fillRect(clutter, QColor(250, 250, 250));
        return image;
    }

    void watchdogSeesTheSceneChange() {
        auto feed = [](Watchdog &dog, qint64 &now, int minutes, const QImage &image) {
            for (int i = 0; i < minutes * 3; ++i)
                dog.onFrame(image, now += 20000);
        };
        const QJsonObject report = runningReport(10, 20);

        // A steady scene, however long, is fine.
        Watchdog steady;
        qint64 now = 0;
        steady.onStatus(report, now);
        feed(steady, now, 12, scene(60));
        QCOMPARE(steady.level(), QString("ok"));
        QVERIFY(steady.sceneChange() < 0.02);

        // A tangle across much of the picture, held for a few samples.
        Watchdog tangle;
        now = 0;
        tangle.onStatus(report, now);
        feed(tangle, now, 7, scene(60));
        feed(tangle, now, 2, scene(60, QRect(0, 15, 192, 66)));
        QCOMPARE(tangle.level(), QString("alert"));
        QCOMPARE(tangle.reason(), QString("scene"));

        // A passing shadow (one sample) is not enough.
        Watchdog shadow;
        now = 0;
        shadow.onStatus(report, now);
        feed(shadow, now, 7, scene(60));
        shadow.onFrame(scene(60, QRect(0, 15, 192, 66)), now += 20000);
        feed(shadow, now, 1, scene(60));
        QCOMPARE(shadow.level(), QString("ok"));

        // The light switched on is not a change in the print...
        Watchdog light;
        now = 0;
        light.onStatus(report, now);
        feed(light, now, 7, scene(60));
        feed(light, now, 3, scene(140));
        QCOMPARE(light.level(), QString("ok"));

        // ...and in the dark there is nothing to judge.
        Watchdog dark;
        now = 0;
        dark.onStatus(report, now);
        feed(dark, now, 12, scene(0).scaled(192, 144));
        QCOMPARE(dark.level(), QString("ok"));
    }

    void printerCommandsNeedAnOnlinePrinter() {
        // None of these may reach a printer that isn't connected, or in the demo.
        QTemporaryDir dir;
        Backend backend(dir.filePath("printer.json"));
        backend.applyReport({{"gcode_state", "RUNNING"}});
        QVERIFY(!backend.pausePrint());
        QVERIFY(!backend.abortPrint());
        QVERIFY(!backend.toggleChamberLight());
        backend.startDemo();
        QVERIFY(!backend.pausePrint());
        QVERIFY(!backend.abortPrint());
        // The demo's made-up print is not watched.
        QCOMPARE(backend.watchLevel(), QString("ok"));
        backend.applyReport({{"gcode_state", "FAILED"}});
        QCOMPARE(backend.watchLevel(), QString("ok"));
    }

    void alertShowsInTheWindow() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.filePath("printer.json"));
        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.addImageProvider("camera", backend.makeCameraProvider());
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto *banner = item(window->contentItem(), "watchBanner");
        QVERIFY(banner);
        QVERIFY(!banner->isVisible());
        backend.testAlert();
        QTRY_VERIFY(banner->isVisible());
        QCOMPARE(item(window->contentItem(), "watchText")->property("text").toString(), QString("⚠  Test alert"));
        // Nothing to pause or abort without a running, connected print.
        QVERIFY(!item(window->contentItem(), "abortButton")->isVisible());
        backend.dismissAlert();
        QTRY_VERIFY(!banner->isVisible());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void watchdogKeysAnswerOnScreen() {
        // The watchdog keys used to act silently unless the camera panel was open: the chip is always visible and
        // every key shows a short message.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.filePath("printer.json"));
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.addImageProvider("camera", backend.makeCameraProvider());
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        auto *settings = window->findChild<QObject *>("settings");
        QTRY_VERIFY(settings->property("opened").toBool());
        QMetaObject::invokeMethod(settings, "close");
        QTRY_VERIFY(!settings->property("visible").toBool());      // the popup holds the keyboard until it has gone

        auto *chip = item(window->contentItem(), "watchChip");
        auto *chipText = item(window->contentItem(), "watchChipText");
        auto *toast = item(window->contentItem(), "toast");
        QVERIFY(chip && chipText && toast);
        QVERIFY(chip->isVisible());
        QVERIFY(!toast->isVisible());
        QCOMPARE(chipText->property("text").toString(), QString("Watchdog on"));
        QCOMPARE(item(window->contentItem(), "lightChipText")->property("text").toString(), QString("Light off"));
        // Each has its own dot: the watchdog green when on and red when off, the light yellow when on and grey when off.
        auto *watchDot = item(window->contentItem(), "watchDot");
        auto *lightDot = item(window->contentItem(), "lightDot");
        QVERIFY(watchDot && lightDot);
        const QColor greenDot = watchDot->property("color").value<QColor>();
        const QColor greyDot = lightDot->property("color").value<QColor>();

        QTest::keyClick(window, 'w');
        QVERIFY(toast->isVisible());
        QVERIFY(!backend.watching());
        QCOMPARE(chipText->property("text").toString(), QString("Watchdog off"));
        QCOMPARE(engine.rootObjects().first()->property("toast").toString(), QString("Watchdog off"));
        QVERIFY(watchDot->property("color").value<QColor>() != greenDot);       // red now
        QCOMPARE(watchDot->property("color").value<QColor>(), engine.rootObjects().first()->property("warning").value<QColor>());
        QCOMPARE(lightDot->property("color").value<QColor>(), greyDot);
        QTest::keyClick(window, 'w');
        QVERIFY(backend.watching());
        QCOMPARE(chipText->property("text").toString(), QString("Watchdog on"));
        QCOMPARE(engine.rootObjects().first()->property("toast").toString(), QString("Watchdog on"));
        QCOMPARE(watchDot->property("color").value<QColor>(), greenDot);

        // Offline there is nothing to pause, light or abort, and each key still says so.
        const QList<QPair<char, QString>> expected = {{'p', "Not possible right now"}, {'l', "Not possible right now"},
                                                      {'x', "Nothing to abort"}, {'d', "Alert dismissed"},
                                                      {'c', "Camera panel shown"}, {'c', "Camera panel hidden"},
                                                      {'u', "Remote view is off"}};
        for (const auto &[key, text] : expected) {
            QTest::keyClick(window, key);
            QCOMPARE(engine.rootObjects().first()->property("toast").toString(), text);
            QVERIFY(toast->isVisible());
        }
        QTRY_VERIFY_WITH_TIMEOUT(!toast->isVisible(), 4000);       // and the message goes away by itself
    }

    void windowLoadsAndAnswersTheKeyboard() {
        // A temp language, theme and config, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.filePath("printer.json"));

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // With no printer saved, it asks for one, and the bare keys wait.
        auto *settings = window->findChild<QObject *>("settings");
        QTRY_VERIFY(settings->property("opened").toBool());
        auto *activity = item(window->contentItem(), "activity");
        QVERIFY(activity);
        QCOMPARE(activity->property("text").toString(), QString("Not set up"));
        QTest::keyClick(window, 'q');
        QVERIFY(settings->property("opened").toBool());

        // Connect waits for all three fields.
        auto *popupItem = settings->property("contentItem").value<QQuickItem *>();
        auto *connectButton = item(popupItem, "connectButton");
        QVERIFY(connectButton);
        QVERIFY(!connectButton->isEnabled());
        auto *host = item(popupItem, "hostField");
        auto *serial = item(popupItem, "serialField");
        auto *code = item(popupItem, "codeField");
        QVERIFY(host && serial && code);
        // The q from before went to the field, not to quitting.
        QCOMPARE(host->property("text").toString(), QString("q"));
        host->setProperty("text", "");
        for (const char c : QByteArray("192.168.1.40"))
            QTest::keyClick(window, c);
        QVERIFY(host->hasActiveFocus());
        QCOMPARE(host->property("text").toString(), QString("192.168.1.40"));
        serial->setProperty("text", "01P00A123456789");
        QVERIFY(!connectButton->isEnabled());
        code->setProperty("text", "12345678");
        QVERIFY(connectButton->isEnabled());
        // The caption reads on the accent: black on the fallback yellow.
        QCOMPARE(connectButton->property("contentItem").value<QQuickItem *>()->property("color").value<QColor>(),
                 theme.accentForeground());

        auto *demo = item(popupItem, "demoButton");
        QVERIFY(demo);
        QMetaObject::invokeMethod(demo, "clicked");
        QTRY_VERIFY(!settings->property("visible").toBool());
        QCOMPARE(backend.connection(), QString("demo"));
        QTRY_COMPARE(backend.model(), QString("ready"));
        QTRY_VERIFY(!activity->property("text").toString().isEmpty());
        QVERIFY(activity->property("text").toString() != "Not set up");
        QCOMPARE(item(window->contentItem(), "job")->property("text").toString(), QString("Twisted vase"));

        // Space stops the turning, and starts it again.
        QVERIFY(window->property("spinning").toBool());
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(!window->property("spinning").toBool());
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(window->property("spinning").toBool());

        QTest::keyClick(window, '+');
        QVERIFY(window->property("zoom").toReal() > 1);
        QTest::keyClick(window, '0');
        QCOMPARE(window->property("zoom").toReal(), 1.0);

        // Wide, narrow and wide again, with a long name: the temperatures stay
        // in the window, and nothing at the top lands on anything else.
        backend.applyReport(QJsonDocument::fromJson(
            R"({"subtask_name": "A rather long name for a desk organiser, two of them, on a textured plate"})").object());
        for (const QSize size : {QSize(1600, 900), QSize(640, 900), QSize(1060, 740), QSize(2400, 1300), QSize(1060, 740)}) {
            window->resize(size);
            QTest::qWait(50);
            auto rect = [&](const char *name) {
                QQuickItem *found = item(window->contentItem(), name);
                return found && found->isVisible() ? found->mapRectToScene(QRectF(0, 0, found->width(), found->height()))
                                                   : QRectF();
            };
            const QRectF windowRect(0, 0, size.width(), size.height());
            const QString where = QString("at %1x%2").arg(size.width()).arg(size.height());
            for (const char *name : {"nozzle", "bed", "link", "job", "activity"}) {
                QVERIFY2(!rect(name).isEmpty(), qPrintable(where + ": " + name + " is missing"));
                QVERIFY2(windowRect.contains(rect(name)), qPrintable(where + ": " + name + " is outside the window"));
            }
            for (const char *name : {"job", "activity"})
                for (const char *other : {"nozzle", "bed", "link"})
                    QVERIFY2(!rect(name).intersects(rect(other)),
                             qPrintable(where + ": " + name + " overlaps " + other));
        }

        auto *help = window->findChild<QObject *>("help");
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        // A Material popup animates out: `opened` drops at once, `visible` after.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        QTest::keyClick(window, 's');
        QTRY_VERIFY(settings->property("opened").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(PrintHudTests)
#include "printhud_tests.moc"
