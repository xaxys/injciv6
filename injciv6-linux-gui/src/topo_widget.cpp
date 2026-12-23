#include "topo_widget.h"
#include "i18n.h"

#include <QPainter>
#include <QPen>
#include <cmath>

namespace icv6_linux {

namespace {

constexpr double kPi = 3.14159265358979323846;

QString vipSuffix(const QString &vip, const QString &fallback) {
    if (vip.isEmpty()) return fallback;
    int dot = vip.lastIndexOf('.');
    return dot >= 0 ? vip.mid(dot) : vip;
}

QColor peerNodeColor(const PeerSnapshot &p) {
    if (p.state == ICV6_PEER_CONNECTED) {
        return p.linkType == ICV6_LINK_RELAY ? QColor(0xE0, 0x8A, 0x1E) : QColor(0x2E, 0xA0, 0x43);
    }
    if (p.state == ICV6_PEER_TIMEOUT) return QColor(0xD9, 0x3F, 0x3C);
    return QColor(0x2F, 0x81, 0xF7);
}

} // namespace

TopoWidget::TopoWidget(QWidget *parent) : QWidget(parent) {
    setMinimumSize(190, 170);
    setMaximumWidth(240);
}

void TopoWidget::setSnapshot(const StateSnapshot *snap, bool gameRunning, bool dllLoaded) {
    gameRunning_ = gameRunning;
    dllLoaded_ = dllLoaded;
    if (snap && snap->alive) {
        hasSnap_ = true;
        snap_ = *snap;
    } else {
        hasSnap_ = false;
    }
    update();
}

void TopoWidget::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const QRect r = rect().adjusted(1, 1, -1, -1);
    p.fillRect(r, palette().base());
    p.setPen(palette().mid().color());
    p.drawRoundedRect(r, 6, 6);

    if (!hasSnap_) {
        p.setPen(palette().placeholderText().color());
        QString msg = !gameRunning_ ? trText("Civ6 not running")
                                    : (dllLoaded_ ? trText("DLL loaded\n(no live state file)") : trText("Not injected"));
        p.drawText(r, Qt::AlignCenter, msg);
        return;
    }

    struct Node {
        QPointF pos;
        QString label;
        QString sub;
        QColor color;
        bool me = false;
    };
    struct Link {
        int a; // -1 = host
        int b;
        int kind;
    };

    const double cx = r.center().x();
    const double rad = 18.0;
    Node host;
    QVector<Node> others;
    QVector<Link> links;

    const QColor cGreen(0x2E, 0xA0, 0x43);
    const QColor cBlue(0x2F, 0x81, 0xF7);
    const QColor cOrange(0xE0, 0x8A, 0x1E);

    if (snap_.role == ICV6_ROLE_HOST) {
        host = {{cx, r.center().y() - 8.0}, trText("Host"), vipSuffix(snap_.hostVip, ".1"), cGreen, true};
        int n = snap_.peers.size();
        double ring = std::min(r.width(), r.height() - 28) * 0.5 - 30.0;
        if (ring < 28.0) ring = 28.0;
        for (int i = 0; i < n; ++i) {
            const auto &pe = snap_.peers[i];
            double ang = -kPi / 2.0 + 2.0 * kPi * i / std::max(1, n);
            others.push_back({
                {cx + ring * std::cos(ang), host.pos.y() + ring * std::sin(ang)},
                QString("P%1").arg(i + 1),
                vipSuffix(pe.vip, "?"),
                peerNodeColor(pe),
                false,
            });
            links.push_back({-1, i, ICV6_LINK_HOST_DIRECT});
        }
    } else {
        host = {
            {cx, r.top() + 34.0},
            trText("Host"),
            vipSuffix(snap_.hostVip, ".1"),
            snap_.hasFlag(ICV6_FLAG_HOST_CONNECTED) ? cGreen : cBlue,
            false,
        };
        QVector<PeerSnapshot> clients;
        for (const auto &pe : snap_.peers) {
            if (!pe.isHost) clients.push_back(pe);
        }
        int total = clients.size() + 1;
        double baseY = r.bottom() - 48.0;
        for (int i = 0; i < total; ++i) {
            double x = r.left() + r.width() * double(i + 1) / double(total + 1);
            double y = baseY - 16.0 * std::sin(kPi * double(i + 1) / double(total + 1));
            if (i == 0) {
                others.push_back({{x, y}, trText("Me"), vipSuffix(snap_.localVip, "?"), cBlue, true});
            } else {
                const auto &pe = clients[i - 1];
                others.push_back({{x, y}, QString("P%1").arg(i), vipSuffix(pe.vip, "?"), peerNodeColor(pe), false});
            }
        }
        links.push_back({-1, 0, ICV6_LINK_HOST_DIRECT});
        for (int i = 0; i < clients.size(); ++i) {
            if (clients[i].linkType == ICV6_LINK_P2P) {
                links.push_back({0, i + 1, ICV6_LINK_P2P});
            } else {
                links.push_back({-1, i + 1, ICV6_LINK_RELAY});
            }
        }
    }

    auto nodePos = [&](int idx) -> QPointF { return idx == -1 ? host.pos : others[idx].pos; };

    for (const auto &l : links) {
        QPen pen(l.kind == ICV6_LINK_RELAY ? cOrange : cGreen, 2.0,
                 l.kind == ICV6_LINK_RELAY ? Qt::DashLine : Qt::SolidLine, Qt::RoundCap);
        p.setPen(pen);
        p.drawLine(nodePos(l.a), nodePos(l.b));
    }

    QFont f = font();
    f.setPointSizeF(std::max(7.5, f.pointSizeF() - 1.0));
    QFont fb = f;
    fb.setBold(true);

    auto drawNode = [&](const Node &n) {
        QRectF nr(n.pos.x() - rad, n.pos.y() - rad, rad * 2.0, rad * 2.0);
        p.setBrush(n.color);
        p.setPen(n.me ? QPen(palette().text().color(), 2.0) : QPen(Qt::NoPen));
        p.drawEllipse(nr);

        p.setFont(fb);
        p.setPen(Qt::white);
        p.drawText(nr, Qt::AlignCenter, n.label);

        p.setFont(f);
        p.setPen(palette().text().color());
        QRectF sr(n.pos.x() - 32.0, n.pos.y() + rad + 2.0, 64.0, 14.0);
        p.drawText(sr, Qt::AlignHCenter | Qt::AlignTop, n.sub);
    };

    drawNode(host);
    for (const auto &n : others) drawNode(n);

    p.setFont(f);
    p.setPen(palette().placeholderText().color());
    QRectF leg(r.left() + 4, r.bottom() - 18, r.width() - 8, 16);
    p.drawText(leg, Qt::AlignCenter, trText("── Direct   ┄┄ Relay"));
}

} // namespace icv6_linux
