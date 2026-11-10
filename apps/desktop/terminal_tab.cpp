#include "terminal_tab.h"

#include "terminal_widget.h"

#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>

namespace {

constexpr char StatsCommand[] = R"SH(
printf 'os=%s\n' "$(sed -n 's/^PRETTY_NAME="\(.*\)"$/\1/p' /etc/os-release 2>/dev/null | head -n1)"
printf 'kernel=%s\n' "$(uname -sr 2>/dev/null)"
printf 'shell=%s\n' "${SHELL:-$(getent passwd "$(id -un 2>/dev/null)" 2>/dev/null | cut -d: -f7)}"
printf 'users=%s\n' "$(who 2>/dev/null | wc -l | tr -d ' ')"
printf 'uptime=%s\n' "$(cut -d. -f1 /proc/uptime 2>/dev/null)"
awk '/^MemTotal:/{t=$2} /^MemAvailable:/{a=$2} END{if(t>0) printf "ram=%d\n", (t-a)*100/t}' /proc/meminfo 2>/dev/null
df -P / 2>/dev/null | awk 'NR==2{gsub("%","",$5); print "disk=" $5}'
awk '/^cpu /{total=0; for(i=2;i<=9;i++) total+=$i; printf "cpu_total=%.0f\ncpu_idle=%.0f\n", total, $5+$6}' /proc/stat 2>/dev/null
awk 'NR>2 {gsub(":", " "); rx+=$2; tx+=$10} END{printf "rx=%.0f\ntx=%.0f\n", rx, tx}' /proc/net/dev 2>/dev/null
)SH";

struct RemoteStats {
    bool hasInfo = false;
    bool hasStats = false;
    QString os;
    QString kernel;
    QString shell;
    int users = -1;
    int cpu = -1;
    int ram = -1;
    int disk = -1;
    long long uptime = -1;
    qint64 cpuTotal = -1;
    qint64 cpuIdle = -1;
    qint64 rx = -1;
    qint64 tx = -1;
    double rxRate = -1;
    double txRate = -1;
};

struct StatsResult {
    QString output;
    QString error;
};

RemoteStats parseStats(const QString &output) {
    RemoteStats stats;
    for (const QString &line : output.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const int separator = line.indexOf(QLatin1Char('='));
        if (separator <= 0) {
            continue;
        }
        const QString key = line.left(separator).trimmed();
        const QString value = line.mid(separator + 1).trimmed();
        if (value.isEmpty()) {
            continue;
        }
        if (key == QStringLiteral("os")) {
            stats.os = value;
        } else if (key == QStringLiteral("kernel")) {
            stats.kernel = value;
        } else if (key == QStringLiteral("shell")) {
            stats.shell = value;
        } else if (key == QStringLiteral("users")) {
            stats.users = value.toInt();
        } else if (key == QStringLiteral("cpu")) {
            stats.cpu = value.toInt();
        } else if (key == QStringLiteral("ram")) {
            stats.ram = value.toInt();
        } else if (key == QStringLiteral("disk")) {
            stats.disk = value.toInt();
        } else if (key == QStringLiteral("uptime")) {
            stats.uptime = value.toLongLong();
        } else if (key == QStringLiteral("cpu_total")) {
            stats.cpuTotal = value.toLongLong();
        } else if (key == QStringLiteral("cpu_idle")) {
            stats.cpuIdle = value.toLongLong();
        } else if (key == QStringLiteral("rx")) {
            stats.rx = value.toLongLong();
        } else if (key == QStringLiteral("tx")) {
            stats.tx = value.toLongLong();
        }
    }
    stats.hasInfo = !stats.os.isEmpty() || !stats.kernel.isEmpty() ||
                    !stats.shell.isEmpty() || stats.users >= 0;
    stats.hasStats = stats.cpuTotal >= 0 || stats.ram >= 0 || stats.disk >= 0 ||
                     stats.uptime >= 0 || stats.rx >= 0;
    return stats;
}

QString formatUptime(long long seconds) {
    if (seconds < 0) {
        return QStringLiteral("—");
    }
    const long long days = seconds / 86400;
    const long long hours = (seconds % 86400) / 3600;
    const long long minutes = (seconds % 3600) / 60;
    if (days > 0) {
        return QStringLiteral("%1g %2h").arg(days).arg(hours);
    }
    if (hours > 0) {
        return QStringLiteral("%1h %2m").arg(hours).arg(minutes);
    }
    return QStringLiteral("%1m").arg(minutes);
}

QString formatRate(double bytesPerSecond) {
    if (bytesPerSecond < 0) {
        return QStringLiteral("—");
    }
    if (bytesPerSecond < 1024.0) {
        return QStringLiteral("%1 B/s").arg(bytesPerSecond, 0, 'f', 0);
    }
    if (bytesPerSecond < 1024.0 * 1024.0) {
        return QStringLiteral("%1 KB/s").arg(bytesPerSecond / 1024.0, 0, 'f', 1);
    }
    if (bytesPerSecond < 1024.0 * 1024.0 * 1024.0) {
        return QStringLiteral("%1 MB/s")
            .arg(bytesPerSecond / (1024.0 * 1024.0), 0, 'f', 1);
    }
    return QStringLiteral("%1 GB/s")
        .arg(bytesPerSecond / (1024.0 * 1024.0 * 1024.0), 0, 'f', 1);
}

QString percentText(int percent) {
    return percent < 0 ? QStringLiteral("—")
                       : QStringLiteral("%1%").arg(percent);
}

QColor metricColor(const Palette &palette, int percent) {
    if (percent < 0) {
        return QColor(palette.overlay0);
    }
    if (percent >= 90) {
        return QColor(palette.red);
    }
    if (percent >= 70) {
        return QColor(palette.yellow);
    }
    return QColor(palette.green);
}

class StatsBar : public QWidget {
public:
    explicit StatsBar(QWidget *parent = nullptr) : QWidget(parent) {
        setFixedHeight(58);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setAttribute(Qt::WA_OpaquePaintEvent);
    }

    void setPalette(const Palette &palette) {
        m_palette = palette;
        update();
    }

    void clear() {
        m_cpu = -1;
        m_ram = -1;
        m_disk = -1;
        m_uptime = -1;
        m_rxRate = -1;
        m_txRate = -1;
        m_rxHistory.clear();
        m_txHistory.clear();
        update();
    }

    void setStats(const RemoteStats &stats) {
        m_cpu = stats.cpu;
        m_ram = stats.ram;
        m_disk = stats.disk;
        m_uptime = stats.uptime;
        m_rxRate = stats.rxRate;
        m_txRate = stats.txRate;
        if (stats.rxRate >= 0) {
            m_rxHistory.append(stats.rxRate);
            while (m_rxHistory.size() > 48) {
                m_rxHistory.removeFirst();
            }
        }
        if (stats.txRate >= 0) {
            m_txHistory.append(stats.txRate);
            while (m_txHistory.size() > 48) {
                m_txHistory.removeFirst();
            }
        }
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), QColor(m_palette.surface0));
        painter.setPen(QColor(m_palette.surface1));
        painter.drawLine(0, 0, width(), 0);

        QFont labelFont(QStringLiteral("JetBrains Mono"));
        labelFont.setStyleHint(QFont::Monospace);
        labelFont.setPointSizeF(8.0);
        labelFont.setWeight(QFont::DemiBold);
        QFont valueFont(QStringLiteral("JetBrains Mono"));
        valueFont.setStyleHint(QFont::Monospace);
        valueFont.setPointSizeF(10.0);
        valueFont.setWeight(QFont::DemiBold);

        int x = 12;
        drawMetric(painter, x, labelFont, valueFont, QStringLiteral("CPU"), m_cpu);
        x += 104;
        drawMetric(painter, x, labelFont, valueFont, QStringLiteral("RAM"), m_ram);
        x += 104;
        drawMetric(painter, x, labelFont, valueFont, QStringLiteral("DISK"), m_disk);
        x += 104;

        painter.setFont(labelFont);
        painter.setPen(QColor(m_palette.overlay0));
        painter.drawText(x, 22, QStringLiteral("UP"));
        painter.setFont(valueFont);
        painter.setPen(QColor(m_palette.text));
        painter.drawText(x + 26, 22, formatUptime(m_uptime));

        const int networkX = std::max(462, width() - 230);
        painter.setFont(labelFont);
        painter.setPen(QColor(m_palette.overlay0));
        painter.drawText(networkX, 22, QStringLiteral("NET"));
        painter.setFont(labelFont);
        painter.setPen(QColor(m_palette.blue));
        painter.drawText(networkX + 32, 22, QStringLiteral("↓ ") + formatRate(m_rxRate));
        painter.setPen(QColor(m_palette.peach));
        painter.drawText(networkX + 32, 36, QStringLiteral("↑ ") + formatRate(m_txRate));

        const QRectF spark(networkX + 32, 40, std::max(0, width() - networkX - 44),
                           10);
        if (spark.width() > 8) {
            double maximum = 1.0;
            if (!m_rxHistory.isEmpty()) {
                maximum = std::max(
                    maximum, *std::max_element(m_rxHistory.begin(), m_rxHistory.end()));
            }
            if (!m_txHistory.isEmpty()) {
                maximum = std::max(
                    maximum, *std::max_element(m_txHistory.begin(), m_txHistory.end()));
            }
            drawSparkline(painter, spark, m_rxHistory, QColor(m_palette.blue), maximum);
            drawSparkline(painter, spark, m_txHistory, QColor(m_palette.peach), maximum);
        }
    }

private:
    void drawMetric(QPainter &painter, int x, const QFont &labelFont,
                    const QFont &valueFont, const QString &label, int percent) {
        painter.setFont(labelFont);
        painter.setPen(QColor(m_palette.overlay0));
        painter.drawText(x, 22, label);
        painter.setFont(valueFont);
        painter.setPen(metricColor(m_palette, percent));
        painter.drawText(x + 34, 22, percentText(percent));

        const QRectF track(x, 30, 72, 4);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(m_palette.surface1));
        painter.drawRoundedRect(track, 2.0, 2.0);
        if (percent > 0) {
            QRectF fill = track;
            fill.setWidth(track.width() * std::min(percent, 100) / 100.0);
            painter.setBrush(metricColor(m_palette, percent));
            painter.drawRoundedRect(fill, 2.0, 2.0);
        }
    }

    static void drawSparkline(QPainter &painter, const QRectF &rect,
                              const QVector<double> &values, const QColor &color,
                              double maximum) {
        if (values.isEmpty() || rect.width() <= 0) {
            return;
        }
        const int count = values.size();
        const double step = count > 1 ? rect.width() / (count - 1) : 0.0;
        QPainterPath path;
        for (int i = 0; i < count; ++i) {
            const double x = rect.left() + i * step;
            const double y = rect.bottom() -
                             std::clamp(values.at(i) / maximum, 0.0, 1.0) *
                                 rect.height();
            if (i == 0) {
                path.moveTo(x, y);
            } else {
                path.lineTo(x, y);
            }
        }
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        QPen pen(color, 1.4);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
        painter.restore();
    }

    Palette m_palette;
    int m_cpu = -1;
    int m_ram = -1;
    int m_disk = -1;
    long long m_uptime = -1;
    double m_rxRate = -1;
    double m_txRate = -1;
    QVector<double> m_rxHistory;
    QVector<double> m_txHistory;
};

} // namespace

TerminalTab::TerminalTab(const ConnectionRecord &connection, const QString &password,
                         const QString &passphrase, const JumpHostRecord &jump,
                         const Palette &palette, QWidget *parent)
    : QWidget(parent), m_palette(palette) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_infoBar = new QFrame(this);
    m_infoBar->setObjectName(QStringLiteral("terminalInfo"));
    m_infoBar->setFixedHeight(26);
    auto *infoLayout = new QHBoxLayout(m_infoBar);
    infoLayout->setContentsMargins(10, 0, 10, 0);
    m_infoLabel = new QLabel(m_infoBar);
    m_infoLabel->setTextFormat(Qt::PlainText);
    m_infoLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    infoLayout->addWidget(m_infoLabel, 1);
    m_infoBar->hide();
    layout->addWidget(m_infoBar);

    m_terminal = new TerminalWidget(connection, password, passphrase, jump,
                                    palette, this);
    layout->addWidget(m_terminal, 1);

    auto *statsBar = new StatsBar(this);
    m_statsBar = statsBar;
    statsBar->setPalette(palette);
    statsBar->hide();
    layout->addWidget(statsBar);

    applyPalette(palette);

    m_statsTimer = new QTimer(this);
    m_statsTimer->setSingleShot(true);
    connect(m_statsTimer, &QTimer::timeout, this, &TerminalTab::pollStats);

    connect(m_terminal, &TerminalWidget::sessionEnded, this,
            &TerminalTab::sessionEnded);
    connect(m_terminal, &TerminalWidget::connectionFailed, this,
            &TerminalTab::connectionFailed);
    connect(m_terminal, &TerminalWidget::notification, this,
            &TerminalTab::notification);
    connect(m_terminal, &TerminalWidget::connectionStateChanged, this,
            [this](bool connected) {
                if (connected) {
                    resetStats();
                    m_networkClock.start();
                    m_infoLabel->setText(
                        QStringLiteral("Raccolta informazioni remote…"));
                    m_infoBar->show();
                    m_statsTimer->start(0);
                } else {
                    m_statsTimer->stop();
                    m_polling = false;
                    resetStats();
                    m_infoBar->hide();
                }
                emit connectionStateChanged(connected);
            });
}

TerminalTab::~TerminalTab() {
    m_statsTimer->stop();
    if (m_statsWatcher != nullptr) {
        m_statsWatcher->disconnect(this);
        m_statsWatcher->waitForFinished();
        m_statsWatcher = nullptr;
    }
}

void TerminalTab::start() {
    m_terminal->start();
}

qint64 TerminalTab::connectionId() const {
    return m_terminal->connectionId();
}

bool TerminalTab::isConnected() const {
    return m_terminal->isConnected();
}

qint64 TerminalTab::sessionStartedAt() const {
    return m_terminal->sessionStartedAt();
}

ScampiSsh *TerminalTab::sshHandle() const {
    return m_terminal->sshHandle();
}

void TerminalTab::applyPalette(const Palette &palette) {
    m_palette = palette;
    m_infoBar->setStyleSheet(
        QStringLiteral("QFrame#terminalInfo { background-color: %1; "
                       "border-bottom: 1px solid %2; } "
                       "QLabel { color: %3; font-family: 'JetBrains Mono'; "
                       "font-size: 11px; }")
            .arg(palette.surface0, palette.surface1, palette.subtext0));
    static_cast<StatsBar *>(m_statsBar)->setPalette(palette);
}

void TerminalTab::resetStats() {
    m_previousCpuTotal = -1;
    m_previousCpuIdle = -1;
    m_previousRx = -1;
    m_previousTx = -1;
    m_networkClock.invalidate();
    auto *statsBar = static_cast<StatsBar *>(m_statsBar);
    statsBar->clear();
    statsBar->hide();
}

void TerminalTab::pollStats() {
    if (m_polling || !m_terminal->isConnected() ||
        m_terminal->sshHandle() == nullptr) {
        return;
    }
    m_polling = true;
    ScampiSsh *session = m_terminal->sshHandle();
    auto *watcher = new QFutureWatcher<StatsResult>(this);
    m_statsWatcher = watcher;
    connect(watcher, &QFutureWatcher<StatsResult>::finished, this,
            [this, watcher]() {
                const StatsResult result = watcher->result();
                watcher->deleteLater();
                if (m_statsWatcher == watcher) {
                    m_statsWatcher = nullptr;
                }
                m_polling = false;
                if (!m_terminal->isConnected()) {
                    return;
                }
                auto *statsBar = static_cast<StatsBar *>(m_statsBar);
                if (!result.error.isEmpty()) {
                    m_infoLabel->setText(
                        QStringLiteral("Informazioni remote non disponibili: %1")
                            .arg(result.error));
                    statsBar->hide();
                    m_statsTimer->start(5000);
                    return;
                }
                RemoteStats stats = parseStats(result.output);
                if (!stats.hasInfo && !stats.hasStats) {
                    m_infoLabel->setText(
                        QStringLiteral("Informazioni remote non disponibili."));
                    m_infoBar->show();
                    statsBar->hide();
                    m_statsTimer->start(5000);
                    return;
                }

                if (stats.hasInfo) {
                    QStringList parts;
                    parts << (stats.os.isEmpty() ? stats.kernel : stats.os);
                    if (stats.users >= 0) {
                        parts << QStringLiteral("%1 sessioni").arg(stats.users);
                    }
                    if (!stats.shell.isEmpty()) {
                        parts << stats.shell;
                    }
                    parts.removeAll(QString());
                    m_infoLabel->setText(parts.join(QStringLiteral("  ·  ")));
                    m_infoBar->show();
                } else {
                    m_infoBar->hide();
                }

                if (stats.hasStats) {
                    if (stats.cpuTotal >= 0 && m_previousCpuTotal >= 0) {
                        const qint64 totalDelta = stats.cpuTotal - m_previousCpuTotal;
                        const qint64 idleDelta = stats.cpuIdle - m_previousCpuIdle;
                        if (totalDelta > 0 && idleDelta >= 0 &&
                            idleDelta <= totalDelta) {
                            stats.cpu = static_cast<int>(
                                qRound(100.0 * (totalDelta - idleDelta) / totalDelta));
                        }
                    }
                    m_previousCpuTotal = stats.cpuTotal;
                    m_previousCpuIdle = stats.cpuIdle;

                    if (m_networkClock.isValid()) {
                        const double seconds = m_networkClock.restart() / 1000.0;
                        if (stats.rx >= 0 && m_previousRx >= 0 && seconds > 0.0) {
                            stats.rxRate =
                                std::max<qint64>(0, stats.rx - m_previousRx) / seconds;
                        }
                        if (stats.tx >= 0 && m_previousTx >= 0 && seconds > 0.0) {
                            stats.txRate =
                                std::max<qint64>(0, stats.tx - m_previousTx) / seconds;
                        }
                    } else {
                        m_networkClock.start();
                    }
                    m_previousRx = stats.rx;
                    m_previousTx = stats.tx;

                    statsBar->setStats(stats);
                    statsBar->show();
                } else {
                    statsBar->hide();
                }
                m_statsTimer->start(1000);
            });
    watcher->setFuture(QtConcurrent::run([session]() {
        StatsResult result;
        result.output =
            sshExec(session, QString::fromUtf8(StatsCommand), &result.error);
        return result;
    }));
}
