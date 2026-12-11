#include "remoteview.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include "backend.h"
#include "theme.h"

namespace {
constexpr int maxHead = 8192;

QByteArray statusText(int code) {
    switch (code) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 405: return "Method Not Allowed";
    default: return "Not Found";
    }
}
}  // namespace

RemoteView::RemoteView(Backend *backend, Theme *theme, const QString &configPath, QObject *parent)
    : QObject(parent), m_backend(backend), m_theme(theme) {
    const QString path = configPath.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + "/remote.json" : configPath;
    m_token = loadOrMakeToken(path);
    connect(&m_server, &QTcpServer::newConnection, this, &RemoteView::accept);
    m_retry.setInterval(30000);
    connect(&m_retry, &QTimer::timeout, this, [this] {
        if (!m_server.isListening())
            start();
    });
}

QByteArray RemoteView::loadOrMakeToken(const QString &path) const {
    QFile in(path);
    if (in.open(QIODevice::ReadOnly)) {
        const QByteArray saved = QJsonDocument::fromJson(in.readAll()).object().value("token").toString().toLatin1();
        if (saved.size() >= 32)
            return saved;
    }
    QByteArray bytes(24, 0);
    QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(bytes.data()), bytes.size() / 4);
    const QByteArray token = bytes.toHex();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile out(path);
    if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        out.setPermissions(QFile::ReadOwner | QFile::WriteOwner);   // before the token goes in
        out.write(QJsonDocument(QJsonObject{{"token", QString::fromLatin1(token)}}).toJson());
    }
    return token;
}

QHostAddress RemoteView::tailscaleAddress() {
    const QNetworkInterface tailscale = QNetworkInterface::interfaceFromName("tailscale0");
    if (!tailscale.isValid() || !(tailscale.flags() & QNetworkInterface::IsUp))
        return {};
    for (const QNetworkAddressEntry &entry : tailscale.addressEntries())
        if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol)
            return entry.ip();
    return {};
}

void RemoteView::start() {
    if (qEnvironmentVariableIsSet("PRINTHUD_NO_REMOTE") || m_server.isListening())
        return;
    const quint16 port = qEnvironmentVariableIsSet("PRINTHUD_REMOTE_PORT")
        ? quint16(qEnvironmentVariableIntValue("PRINTHUD_REMOTE_PORT")) : quint16(8765);
    const QHostAddress address = tailscaleAddress();
    if (address.isNull() || !listenOn(address, port))
        m_retry.start();
}

bool RemoteView::listenOn(const QHostAddress &address, quint16 port) {
    if (!m_server.listen(address, port))
        return false;
    m_backend->setRemoteUrl(url());
    return true;
}

QString RemoteView::url() const {
    if (!m_server.isListening())
        return {};
    return QString("http://%1:%2/?t=%3").arg(m_server.serverAddress().toString()).arg(m_server.serverPort()).arg(token());
}

bool RemoteView::tokensEqual(const QByteArray &a, const QByteArray &b) {
    int diff = a.size() ^ b.size();
    for (int i = 0; i < a.size(); ++i)
        diff |= a.at(i) ^ b.at(i % qMax(1, b.size()));
    return diff == 0;
}

void RemoteView::accept() {
    while (QTcpSocket *socket = m_server.nextPendingConnection()) {
        auto *buffer = new QByteArray;
        connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
            buffer->append(socket->readAll());
            const int end = buffer->indexOf("\r\n\r\n");
            if (end < 0 && buffer->size() <= maxHead)
                return;
            const QByteArray response = end < 0 ? reply(400, "text/plain", "Bad request")
                                                : respond(buffer->left(end));
            buffer->clear();
            socket->write(response);
            socket->disconnectFromHost();
        });
        connect(socket, &QTcpSocket::disconnected, socket, [socket, buffer] {
            delete buffer;
            socket->deleteLater();
        });
        QTimer::singleShot(8000, socket, [socket] { socket->abort(); });   // slow or silent clients
    }
}

QByteArray RemoteView::reply(int code, const QByteArray &type, const QByteArray &body) {
    QByteArray out = "HTTP/1.1 " + QByteArray::number(code) + " " + statusText(code) + "\r\n";
    out += "Content-Type: " + type + "\r\n";
    out += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    out += "Cache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n";
    out += "Content-Security-Policy: default-src 'none'; img-src 'self'; style-src 'unsafe-inline'; "
           "script-src 'unsafe-inline'; connect-src 'self'; base-uri 'none'; form-action 'none'\r\n";
    out += "Connection: close\r\n\r\n";
    return out + body;
}

QByteArray RemoteView::respond(const QByteArray &requestHead) {
    const QList<QByteArray> line = requestHead.left(requestHead.indexOf("\r\n")).split(' ');
    if (line.size() < 2)
        return reply(400, "text/plain", "Bad request");
    if (line.at(0) != "GET")
        return reply(405, "text/plain", "Method not allowed");
    const QUrl target = QUrl::fromEncoded(line.at(1), QUrl::TolerantMode);
    const QByteArray given = QUrlQuery(target).queryItemValue("t").toLatin1();
    // Without the token every path looks the same: nothing here.
    if (!tokensEqual(given, m_token))
        return reply(404, "text/plain", "Not found");
    const QString path = target.path();
    if (path == "/")
        return reply(200, "text/html; charset=utf-8", page());
    if (path == "/status.json") {
        m_backend->remoteSeen();
        return reply(200, "application/json", status());
    }
    if (path == "/frame.jpg") {
        m_backend->remoteSeen();
        const QByteArray jpeg = frame();
        return jpeg.isEmpty() ? reply(404, "text/plain", "No picture yet") : reply(200, "image/jpeg", jpeg);
    }
    return reply(404, "text/plain", "Not found");
}

QByteArray RemoteView::frame() {
    if (m_backend->cameraSerial() == m_jpegSerial && !m_jpeg.isEmpty())
        return m_jpeg;
    const QImage image = m_backend->latestFrame();
    if (image.isNull())
        return {};
    QBuffer buffer(&m_jpeg);
    m_jpeg.clear();
    buffer.open(QIODevice::WriteOnly);
    image.scaledToWidth(qMin(image.width(), 960), Qt::SmoothTransformation).save(&buffer, "JPG", 78);
    m_jpegSerial = m_backend->cameraSerial();
    return m_jpeg;
}

QByteArray RemoteView::status() const {
    const qint64 age = m_backend->frameAgeMs();
    const QJsonObject json{
        {"job", m_backend->jobName()},
        {"state", m_backend->state()},
        {"connection", m_backend->connection()},
        {"percent", m_backend->percent()},
        {"layer", m_backend->layer()},
        {"layers", m_backend->totalLayers()},
        {"remaining", m_backend->remainingMinutes()},
        {"nozzle", int(m_backend->nozzleTemp() + 0.5)},
        {"nozzleTarget", int(m_backend->nozzleTarget() + 0.5)},
        {"bed", int(m_backend->bedTemp() + 0.5)},
        {"bedTarget", int(m_backend->bedTarget() + 0.5)},
        {"watching", m_backend->watching()},
        {"level", m_backend->watchLevel()},
        {"reason", m_backend->watchText(m_backend->watchReason(), m_backend->watchDetail())},
        {"light", m_backend->chamberLight()},
        {"cameraLive", m_backend->cameraLive()},
        {"dark", m_backend->cameraDark()},
        {"frameAge", age < 0 ? -1 : int(age / 1000)},
    };
    return QJsonDocument(json).toJson(QJsonDocument::Compact);
}

QByteArray RemoteView::page() const {
    const QVariantMap colors = m_theme->colors();
    auto color = [&](const char *key, const QString &fallback) {
        const QColor c = colors.value(key).value<QColor>();
        return c.isValid() ? c.name() : fallback;
    };
    const QString bg = m_theme->background().name(), fg = m_theme->foreground().name();
    const QString css = QString(
        ":root{--bg:%1;--fg:%2;--accent:%3;--green:%4;--red:%5;--yellow:%6;--r:%7px}")
        .arg(bg, fg, m_theme->accent().name(), color("green", "#98c379"), color("red", "#e06c75"),
             color("yellow", "#e5c07b")).arg(m_theme->radius());
    static const char *body = R"HTML(
*{box-sizing:border-box}
[hidden]{display:none!important}
body{margin:0;background:var(--bg);color:var(--fg);font:14px/1.45 ui-monospace,"JetBrains Mono",monospace;
  min-height:100vh;display:flex;justify-content:center}
main{width:100%;max-width:760px;padding:18px 16px 40px}
.dim{opacity:.6}
h1{font-size:15px;letter-spacing:.14em;text-transform:uppercase;margin:0 0 14px;display:flex;justify-content:space-between;gap:12px}
h1 span{color:var(--accent)}
#banner{padding:10px 12px;border:1px solid var(--yellow);border-radius:var(--r);margin-bottom:14px;font-weight:700;
  background:color-mix(in srgb,var(--yellow) 18%,var(--bg))}
#banner.alert{border-color:var(--red);background:color-mix(in srgb,var(--red) 22%,var(--bg))}
#conn{padding:10px 12px;border:1px solid var(--red);border-radius:var(--r);margin-bottom:14px;color:var(--red);font-weight:700}
.frame{position:relative;background:#000;border-radius:var(--r);aspect-ratio:4/3;margin-bottom:14px;overflow:hidden}
.frame img{width:100%;height:100%;object-fit:contain;display:block}
.frame .msg{position:absolute;inset:0;display:flex;align-items:center;justify-content:center;text-align:center;padding:24px;color:#aaa}
.br{position:absolute;width:22px;height:22px;border:2px solid var(--accent);pointer-events:none}
.br.tl{left:8px;top:8px;border-right:0;border-bottom:0}.br.tr{right:8px;top:8px;border-left:0;border-bottom:0}
.br.bl{left:8px;bottom:8px;border-right:0;border-top:0}.br.brr{right:8px;bottom:8px;border-left:0;border-top:0}
.age{position:absolute;right:12px;bottom:34px;background:#000a;color:#ddd;padding:1px 6px;font-size:11px;border-radius:2px}
.bar{height:10px;border:1px solid color-mix(in srgb,var(--fg) 35%,var(--bg));border-radius:var(--r);overflow:hidden;margin:6px 0 12px}
.bar i{display:block;height:100%;background:var(--accent);width:0}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:10px;margin-bottom:14px}
.cell{border:1px solid color-mix(in srgb,var(--fg) 20%,var(--bg));border-radius:var(--r);padding:8px 10px}
.cell b{display:block;font-size:11px;letter-spacing:.12em;text-transform:uppercase;opacity:.6;font-weight:400}
.cell span{font-size:18px}
.chips{display:flex;gap:18px;flex-wrap:wrap;margin-bottom:14px}
.dot{display:inline-block;width:10px;height:10px;border-radius:50%;margin-right:7px;vertical-align:-1px;background:var(--fg);opacity:.4}
.dot.on{opacity:1}.dot.green{background:var(--green)}.dot.red{background:var(--red)}.dot.yellow{background:var(--yellow)}
footer{font-size:11px;opacity:.5}
)HTML";
    static const char *markup = R"HTML(
<main>
<h1><span id="job">PRINT HUD</span><span id="state" class="dim"></span></h1>
<div id="conn" hidden>Lost contact with Print HUD on the laptop. Is it running and awake?</div>
<div id="banner" hidden></div>
<div class="frame"><img id="pic" alt="Printer camera" hidden>
<div id="msg" class="msg">Waiting for the camera...</div><div id="age" class="age" hidden></div>
<i class="br tl"></i><i class="br tr"></i><i class="br bl"></i><i class="br brr"></i></div>
<div><span id="pct">0%</span> <span class="dim" id="layers"></span> <span class="dim" id="left"></span></div>
<div class="bar"><i id="fill"></i></div>
<div class="grid"><div class="cell"><b>Nozzle</b><span id="nozzle">-</span></div><div class="cell"><b>Bed</b><span id="bed">-</span></div></div>
<div class="chips"><span><i id="wd" class="dot"></i><span id="wdt"></span></span><span><i id="lt" class="dot"></i><span id="ltt"></span></span></div>
<footer>View only. You can't pause or stop the print from here. Pictures refresh every few seconds.</footer>
</main>
)HTML";
    static const char *script = R"HTML(
const q=new URLSearchParams(location.search).get('t')||'',$=i=>document.getElementById(i);
const names={RUNNING:'Printing',PAUSE:'Paused',PREPARE:'Preparing',FINISH:'Finished',FAILED:'Failed',IDLE:'Idle'};
let fails=0,okAt=Date.now();
function render(s){
 $('job').textContent=s.job||'PRINT HUD';$('state').textContent=names[s.state]||s.state||'';
 const b=$('banner');if(s.level!=='ok'&&s.reason){b.hidden=false;b.className=s.level==='alert'?'alert':'';
  b.textContent=(s.level==='alert'?'⚠  ':'')+s.reason}else b.hidden=true;
 $('pct').textContent=s.percent+'%';$('fill').style.width=s.percent+'%';
 $('layers').textContent=s.layers>0?'layer '+s.layer+' of '+s.layers:'';
 const m=s.remaining;$('left').textContent=m>0?(m>=60?Math.floor(m/60)+' h ':'')+(m%60)+' min left':'';
 $('nozzle').textContent=s.nozzle+'° / '+s.nozzleTarget+'°';$('bed').textContent=s.bed+'° / '+s.bedTarget+'°';
 $('wd').className='dot on '+(s.watching?'green':'red');$('wdt').textContent=s.watching?'Watchdog on':'Watchdog off';
 $('lt').className='dot '+(s.light?'on yellow':'');$('ltt').textContent=s.light?'Light on':'Light off';
 const msg=$('msg');
 if(s.connection!=='online'){msg.hidden=false;msg.textContent='The laptop is not connected to the printer.'}
 else if(s.dark){msg.hidden=false;msg.textContent='The chamber light is off, so the picture is black. Turn it on at the laptop (L).'}
 else if(!s.cameraLive&&$('pic').hidden){msg.hidden=false;msg.textContent='Waiting for the camera...'}
 else msg.hidden=true;
 const age=$('age');if(s.frameAge>=0){age.hidden=false;age.textContent=s.frameAge<=1?'live':s.frameAge+' s ago'}else age.hidden=true;
}
async function status(){try{const r=await fetch('status.json?t='+encodeURIComponent(q),{cache:'no-store'});
 if(!r.ok)throw 0;render(await r.json());fails=0;$('conn').hidden=true}catch(e){if(++fails>1)$('conn').hidden=false}}
function frame(){const im=new Image();im.onload=()=>{$('pic').src=im.src;$('pic').hidden=false};
 im.src='frame.jpg?t='+encodeURIComponent(q)+'&n='+Date.now()}
status();frame();setInterval(status,3000);setInterval(frame,2500);
)HTML";
    QByteArray out = "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
                     "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
                     "<meta name=\"robots\" content=\"noindex\"><title>Print HUD</title><style>";
    out += css.toUtf8() + body + "</style></head><body>" + markup + "<script>" + script + "</script></body></html>";
    return out;
}
