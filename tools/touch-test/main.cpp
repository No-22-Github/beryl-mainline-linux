// SPDX-License-Identifier: GPL-2.0
/*
 * beryl touch test: full-screen Qt Widgets canvas for the FT3519 touchscreen.
 *
 * Runs on the same stack as Orbital (Qt 6 + linuxfb + evdevtouch), but with a
 * Widgets canvas instead of Qt Quick so it is easy to build and reason about.
 *
 * What it shows:
 *   - a 120 px grid in panel pixels (1080x2400)
 *   - one coloured trail per touch id, with the current point and pressure
 *   - event rate, active touch count, Qt platform and devicePixelRatio
 *   - CLEAR / SNAP / QUIT buttons in the top-right corner
 *
 * Logs every press/release and every 20th move to stderr; SNAP saves a PNG
 * under /tmp/touch-test/ so it can be pulled over SSH.
 */
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventPoint>
#include <QFont>
#include <QFontMetrics>
#include <QHash>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QScreen>
#include <QTouchEvent>
#include <QVector>
#include <QWidget>
#include <cstdio>

namespace {

constexpr int kGrid = 120;
constexpr int kHudFontPx = 30;

QColor colorForId(int id)
{
    static const QColor colors[] = {
        QColor(0xff, 0x40, 0x40), QColor(0x40, 0xff, 0x40),
        QColor(0x40, 0x80, 0xff), QColor(0xff, 0xd0, 0x40),
        QColor(0xff, 0x40, 0xff), QColor(0x40, 0xff, 0xff),
        QColor(0xff, 0x80, 0x40), QColor(0x80, 0xff, 0x80),
        QColor(0xc0, 0x80, 0xff), QColor(0xff, 0xff, 0xff),
    };
    return colors[(id % 10 + 10) % 10];
}

struct Stroke {
    QColor color;
    QPointF last;
    QPointF current;
    qreal pressure = 0;
    bool down = false;
    int points = 0;
};

} // namespace

class TouchTest : public QWidget {
public:
    TouchTest()
    {
        setAttribute(Qt::WA_AcceptTouchEvents, true);
        setAttribute(Qt::WA_OpaquePaintEvent, true);
        setMouseTracking(true);
        setWindowTitle(QStringLiteral("beryl touch test"));
        setCursor(Qt::BlankCursor);
        m_clock.start();
    }

protected:
    bool event(QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::TouchBegin:
        case QEvent::TouchUpdate:
        case QEvent::TouchEnd: {
            auto *te = static_cast<QTouchEvent *>(event);
            if (event->type() == QEvent::TouchBegin &&
                handleButtons(te->points())) {
                event->accept();
                return true;
            }
            handleTouch(te->points(), event->type() == QEvent::TouchEnd);
            event->accept();
            return true;
        }
        case QEvent::MouseButtonPress:
        case QEvent::MouseMove:
        case QEvent::MouseButtonRelease:
            handleMouse(static_cast<QMouseEvent *>(event));
            return true;
        case QEvent::KeyPress: {
            auto *ke = static_cast<QKeyEvent *>(event);
            if (ke->key() == Qt::Key_Escape || ke->key() == Qt::Key_Q) {
                QApplication::quit();
                return true;
            }
            if (ke->key() == Qt::Key_C) {
                clearCanvas();
                return true;
            }
            if (ke->key() == Qt::Key_S) {
                saveShot();
                return true;
            }
            break;
        }
        default:
            break;
        }
        return QWidget::event(event);
    }

    void resizeEvent(QResizeEvent *) override
    {
        resetCanvas();
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        if (!m_canvas.isNull())
            p.drawImage(0, 0, m_canvas);
        else
            p.fillRect(rect(), Qt::black);
        drawHud(&p);
    }

private:
    QRect clearRect() const { return QRect(width() - 300, 20, 280, 90); }
    QRect snapRect() const { return QRect(width() - 300, 120, 280, 90); }
    QRect quitRect() const { return QRect(width() - 300, 220, 280, 90); }

    void resetCanvas()
    {
        m_canvas = QImage(size(), QImage::Format_RGB32);
        if (m_canvas.isNull())
            return;
        m_canvas.fill(Qt::black);
        QPainter p(&m_canvas);
        p.setPen(QPen(QColor(0x20, 0x20, 0x20), 1));
        for (int x = 0; x < width(); x += kGrid)
            p.drawLine(x, 0, x, height());
        for (int y = 0; y < height(); y += kGrid)
            p.drawLine(0, y, width(), y);
        p.setPen(QPen(QColor(0x40, 0x40, 0x40), 2));
        p.drawRect(0, 0, width() - 1, height() - 1);
        m_active.clear();
        m_strokes.clear();
    }

    void clearCanvas()
    {
        resetCanvas();
        update();
    }

    bool handleButtons(const QList<QEventPoint> &points)
    {
        for (const QEventPoint &pt : points) {
            const QPoint pos = pt.position().toPoint();
            if (clearRect().contains(pos)) {
                clearCanvas();
                return true;
            }
            if (snapRect().contains(pos)) {
                saveShot();
                return true;
            }
            if (quitRect().contains(pos)) {
                QApplication::quit();
                return true;
            }
        }
        return false;
    }

    void handleTouch(const QList<QEventPoint> &points, bool end)
    {
        for (const QEventPoint &pt : points) {
            const int id = pt.id();
            const QPointF pos = pt.position();
            const qreal pressure = pt.pressure();
            const QEventPoint::State state = pt.state();

            if (state == QEventPoint::Pressed) {
                Stroke s;
                s.color = colorForId(id);
                s.last = pos;
                s.current = pos;
                s.pressure = pressure;
                s.down = true;
                s.points = 1;
                m_active.insert(id, s);
                std::fprintf(stderr,
                             "touch down id=%d x=%.1f y=%.1f p=%.3f\n",
                             id, pos.x(), pos.y(), pressure);
            } else if (state == QEventPoint::Updated && m_active.contains(id)) {
                Stroke &s = m_active[id];
                drawSegment(s, s.last, pos);
                s.last = pos;
                s.current = pos;
                s.pressure = pressure;
                s.points++;
                if ((s.points % 20) == 0)
                    std::fprintf(stderr,
                                 "touch move id=%d x=%.1f y=%.1f p=%.3f n=%d\n",
                                 id, pos.x(), pos.y(), pressure, s.points);
            } else if (state == QEventPoint::Released && m_active.contains(id)) {
                Stroke &s = m_active[id];
                drawSegment(s, s.last, pos);
                s.current = pos;
                s.pressure = pressure;
                s.down = false;
                std::fprintf(stderr,
                             "touch up   id=%d x=%.1f y=%.1f p=%.3f n=%d\n",
                             id, pos.x(), pos.y(), pressure, s.points);
                m_strokes.append(s);
                m_active.remove(id);
            }
        }

        if (end) {
            for (auto it = m_active.begin(); it != m_active.end(); ++it) {
                Stroke s = it.value();
                s.down = false;
                m_strokes.append(s);
            }
            m_active.clear();
        }

        m_events++;
        update();
    }

    void handleMouse(QMouseEvent *me)
    {
        const QPointF pos = me->position();
        if (me->type() == QEvent::MouseButtonPress) {
            Stroke s;
            s.color = colorForId(0);
            s.last = pos;
            s.current = pos;
            s.down = true;
            s.points = 1;
            m_active.insert(0, s);
            std::fprintf(stderr, "mouse down x=%.1f y=%.1f\n", pos.x(), pos.y());
        } else if (me->type() == QEvent::MouseMove && m_active.contains(0)) {
            Stroke &s = m_active[0];
            drawSegment(s, s.last, pos);
            s.last = pos;
            s.current = pos;
            s.points++;
        } else if (me->type() == QEvent::MouseButtonRelease && m_active.contains(0)) {
            Stroke &s = m_active[0];
            drawSegment(s, s.last, pos);
            s.current = pos;
            std::fprintf(stderr, "mouse up   x=%.1f y=%.1f\n", pos.x(), pos.y());
            m_strokes.append(s);
            m_active.remove(0);
        }
        m_events++;
        update();
    }

    void drawSegment(Stroke &s, const QPointF &a, const QPointF &b)
    {
        if (m_canvas.isNull())
            return;
        QPainter p(&m_canvas);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setPen(QPen(s.color, 8, Qt::SolidLine, Qt::RoundCap,
                      Qt::RoundJoin));
        p.drawLine(a, b);
        if (a == b)
            p.drawPoint(a);
    }

    void drawHud(QPainter *p)
    {
        QString info = QStringLiteral(
            "beryl touch test  %1x%2  dpr=%3\n"
            "platform=%4  events=%5  %6/s  active=%7\n")
            .arg(width())
            .arg(height())
            .arg(devicePixelRatioF(), 0, 'f', 2)
            .arg(QGuiApplication::platformName())
            .arg(m_events)
            .arg(m_clock.elapsed() > 0
                     ? m_events * 1000.0 / m_clock.elapsed()
                     : 0.0,
                 0, 'f', 1)
            .arg(m_active.size());

        for (auto it = m_active.cbegin(); it != m_active.cend(); ++it) {
            const Stroke &s = it.value();
            info += QStringLiteral("id=%1  x=%2  y=%3  p=%4  n=%5\n")
                        .arg(it.key())
                        .arg(s.current.x(), 0, 'f', 1)
                        .arg(s.current.y(), 0, 'f', 1)
                        .arg(s.pressure, 0, 'f', 3)
                        .arg(s.points);
        }

        QFont font(QStringLiteral("monospace"));
        font.setPixelSize(kHudFontPx);
        p->setFont(font);
        QFontMetrics fm(font);
        const int lines = info.count(QLatin1Char('\n'));
        const int textW = fm.horizontalAdvance(QStringLiteral("M")) * 36;
        const int textH = fm.height() * (lines + 1);
        p->fillRect(QRect(10, 10, textW, textH), QColor(0, 0, 0, 190));
        p->setPen(Qt::white);
        p->drawText(QRect(18, 16, textW - 24, textH - 10),
                    Qt::AlignLeft | Qt::AlignTop, info);

        auto drawButton = [&](const QRect &r, const QString &label) {
            p->fillRect(r, QColor(40, 40, 40, 230));
            p->setPen(QColor(200, 200, 200));
            p->drawRect(r);
            p->setPen(Qt::white);
            p->drawText(r, Qt::AlignCenter, label);
        };
        drawButton(clearRect(), QStringLiteral("CLEAR"));
        drawButton(snapRect(), QStringLiteral("SNAP"));
        drawButton(quitRect(), QStringLiteral("QUIT"));
    }

    void saveShot()
    {
        const QString dir = QStringLiteral("/tmp/touch-test");
        QDir().mkpath(dir);
        const QString path =
            dir + QStringLiteral("/shot-%1.png")
                      .arg(QDateTime::currentDateTime().toString(
                          QStringLiteral("yyyyMMdd-HHmmss")));
        QPixmap pm = grab();
        bool ok = !pm.isNull() && pm.save(path);
        if (!ok && !m_canvas.isNull())
            ok = m_canvas.save(path);
        if (ok)
            std::fprintf(stderr, "screenshot %s (%dx%d)\n", qPrintable(path),
                         width(), height());
        else
            std::fprintf(stderr, "screenshot FAILED %s\n", qPrintable(path));
    }

    QImage m_canvas;
    QHash<int, Stroke> m_active;
    QVector<Stroke> m_strokes;
    QElapsedTimer m_clock;
    quint64 m_events = 0;
};

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    const QScreen *screen = QGuiApplication::primaryScreen();
    if (screen) {
        std::fprintf(stderr,
                     "screen geometry=%dx%d dpr=%.2f platform=%s\n",
                     screen->geometry().width(), screen->geometry().height(),
                     screen->devicePixelRatio(),
                     qPrintable(QGuiApplication::platformName()));
    }
    TouchTest w;
    w.showFullScreen();
    return app.exec();
}
