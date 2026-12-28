#include "terminal_tab.hpp"

#include "terminal_widget.hpp"

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QHash>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

// Same remote commands as Remmona (ui/terminal_widget.py). Remmona reads only
// stdout, while sshExec merges stderr, so each one is wrapped in
// `{ ...; } 2>/dev/null`.
namespace {

constexpr auto StatsCommand =
    R"SH({ printf 'LOAD:%s\nCPU:%s\nMT:%s\nMA:%s\nDU:%s %s\nUP:%s\n' "$(awk '{print $1}' /proc/loadavg)" "$(nproc)" "$(awk '/MemTotal/{print $2}' /proc/meminfo)" "$(awk '/MemAvailable/{print $2}' /proc/meminfo)" "$(df / | awk 'NR==2{print $3}')" "$(df / | awk 'NR==2{print $4}')" "$(awk '{print int($1)}' /proc/uptime)" 2>/dev/null; awk 'NR>2 && !/lo:/{rx+=$2; tx+=$10} END{printf "NRX:%d\nNTX:%d\n", rx+0, tx+0}' /proc/net/dev 2>/dev/null; } 2>/dev/null)SH";

constexpr auto UsersCommand = R"SH({ who | awk '{print $1}' | sort -u | grep -v "^$(whoami)$"; } 2>/dev/null)SH";

constexpr auto OsCommand =
    R"SH({ grep PRETTY_NAME /etc/os-release 2>/dev/null | cut -d'"' -f2 || uname -s -r 2>/dev/null; } 2>/dev/null)SH";

constexpr int StatsIntervalMs = 1000;
constexpr int UsersIntervalMs = 30000;

// Python's round(): ties go to the even neighbor.
int pyRound(const double value) { return static_cast<int>(std::nearbyint(value)); }

// Python's str.split(None, 1) on a stripped string.
QStringList splitFirstWord(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    int index = 0;
    while (index < trimmed.size() && !trimmed.at(index).isSpace()) {
        ++index;
    }
    if (index >= trimmed.size()) {
        return {trimmed};
    }
    return {trimmed.left(index), trimmed.mid(index).trimmed()};
}

} // namespace

namespace {
struct TerminalStatsSection {
    QString label;
    double pct = -1.0; // < 0: no fill bar (Remmona's None)
    QString color; // empty: label color, no fill (Remmona's None)
};
}

namespace {

QVector<TerminalStatsSection> parseStats(const QString &raw, const Palette &p, qint64 &prevRx, qint64 &prevTx) {
    QHash<QString, QString> data;
    for (const QStringList lines = raw.split(QLatin1Char('\n')); const QString &line : lines) {
        const int separator = line.indexOf(QLatin1Char(':'));
        if (separator < 0) {
            continue;
        }
        data.insert(line.left(separator).trimmed(), line.mid(separator + 1).trimmed());
    }

    const auto color = [&p](const double pct) {
        if (pct < 0.60) {
            return p.green;
        }
        if (pct < 0.80) {
            return p.yellow;
        }
        return p.red;
    };
    const auto fmtNet = [](const qint64 bps) {
        if (bps >= 1024LL * 1024) {
            return QStringLiteral("%1M").arg(bps / 1024.0 / 1024.0, 0, 'f', 1);
        }
        if (bps >= 1024) {
            return QStringLiteral("%1K").arg(bps / 1024);
        }
        return QStringLiteral("%1B").arg(bps);
    };
    const auto integer = [&data](const QString &key, qint64 &out) {
        if (!data.contains(key)) {
            return false;
        }
        bool ok = false;
        out = data.value(key).toLongLong(&ok);
        return ok;
    };

    QVector<TerminalStatsSection> sections;

    {
        bool loadOk = false;
        const double load =
            data.contains(QStringLiteral("LOAD")) ? data.value(QStringLiteral("LOAD")).toDouble(&loadOk) : 0.0;
        if (qint64 cpus = 0; loadOk && integer(QStringLiteral("CPU"), cpus) && cpus != 0) {
            const double pct = std::min(1.0, load / static_cast<double>(cpus));
            sections.append(TerminalStatsSection{
                .label = QStringLiteral("CPU %1%").arg(pyRound(pct * 100.0)),
                .pct = pct,
                .color = color(pct),
            });
        }
    }

    {
        qint64 availKb = 0;
        if (qint64 totalKb = 0; integer(QStringLiteral("MT"), totalKb) && integer(QStringLiteral("MA"), availKb)) {
            const qint64 usedKb = totalKb - availKb;
            const double pct = totalKb != 0 ? static_cast<double>(usedKb) / totalKb : 0.0;
            const double usedGb = usedKb / 1024.0 / 1024.0;
            const double totalGb = totalKb / 1024.0 / 1024.0;
            sections.append(TerminalStatsSection{
                .label = QStringLiteral("RAM %1/%2 GB").arg(usedGb, 0, 'f', 1).arg(totalGb, 0, 'f', 1),
                .pct = pct,
                .color = color(pct),
            });
        }
    }

    if (data.contains(QStringLiteral("DU"))) {
        if (const QStringList parts = data.value(QStringLiteral("DU")).split(QLatin1Char(' '), Qt::SkipEmptyParts);
            parts.size() >= 2) {
            bool usedOk = false;
            bool availOk = false;
            const qint64 du = parts.at(0).toLongLong(&usedOk);
            const qint64 da = parts.at(1).toLongLong(&availOk);
            if (usedOk && availOk) {
                const qint64 total = du + da;
                const double pct = total != 0 ? static_cast<double>(du) / total : 0.0;
                sections.append(TerminalStatsSection{
                    .label = QStringLiteral("DSK %1%").arg(pyRound(pct * 100.0)),
                    .pct = pct,
                    .color = color(pct),
                });
            }
        }
    }

    {
        qint64 tx = 0;
        if (qint64 rx = 0; integer(QStringLiteral("NRX"), rx) && integer(QStringLiteral("NTX"), tx)) {
            if (prevRx >= 0) {
                const qint64 drx = std::max<qint64>(0, rx - prevRx);
                const qint64 dtx = std::max<qint64>(0, tx - prevTx);
                const qint64 total = drx + dtx;
                const double pct = std::min(1.0, static_cast<double>(total) / (10.0 * 1024 * 1024));
                sections.append(TerminalStatsSection{
                    .label = QStringLiteral("NET ↓%1 ↑%2").arg(fmtNet(drx), fmtNet(dtx)),
                    .pct = pct,
                    .color = p.blue,
                });
            }
            prevRx = rx;
            prevTx = tx;
        }
    }

    {
        if (qint64 secs = 0; integer(QStringLiteral("UP"), secs)) {
            const qint64 days = secs / 86400;
            qint64 rem = secs % 86400;
            const qint64 hours = rem / 3600;
            rem %= 3600;
            const qint64 mins = rem / 60;
            QString label;
            if (days != 0) {
                label = QStringLiteral("UP %1d %2h").arg(days).arg(hours);
            } else if (hours != 0) {
                label = QStringLiteral("UP %1h %2m").arg(hours).arg(mins);
            } else {
                label = QStringLiteral("UP %1m").arg(mins);
            }
            sections.append(TerminalStatsSection{.label = label, .pct = -1.0, .color = QString()});
        }
    }

    return sections;
}

} // namespace

// Remmona ui/widgets/terminal_bars.py InfoBar.
class TerminalInfoBar : public QWidget {
public:
    explicit TerminalInfoBar(QWidget *parent = nullptr)
        : QWidget(parent) {
        setFixedHeight(32);
        QFont f = font();
        if (f.pointSize() > 0) {
            f.setPointSize(f.pointSize() + 1);
        }
        setFont(f);
    }

    void applyTheme(const Palette &palette) {
        m_bg = QColor(palette.base);
        m_border = QColor(palette.surface0);
        m_muted = QColor(palette.overlay0);
        m_nameColor = QColor(palette.text);
        m_osColor = QColor(palette.blue);
        m_usersColor = QColor(palette.green);
        update();
    }

    void setConnection(const QString &name, const QString &group, const QString &host) {
        m_name = name;
        m_group = group;
        m_host = host;
        update();
    }

    void setGroup(const QString &group) {
        m_group = group;
        update();
    }

    void setOs(const QString &os) {
        m_os = os;
        update();
    }

    void setUsers(const QString &users) {
        m_users = users;
        update();
    }

protected:
    void paintEvent(QPaintEvent * /*event*/) override {
        QPainter painter(this);
        const int w = width();
        const int h = height();
        painter.fillRect(0, 0, w, h, m_bg);
        const QFontMetrics fm = painter.fontMetrics();
        const int ty = (h + fm.ascent() - fm.descent()) / 2;

        int x = 10;
        if (!m_group.isEmpty()) {
            painter.setPen(m_muted);
            const QString text = m_group + QStringLiteral("  /  ");
            painter.drawText(x, ty, text);
            x += fm.horizontalAdvance(text);
        }

        painter.setPen(m_nameColor);
        painter.drawText(x, ty, m_name);
        x += fm.horizontalAdvance(m_name);

        if (!m_host.isEmpty()) {
            const auto sep = QStringLiteral("  (");
            painter.setPen(m_muted);
            painter.drawText(x, ty, sep);
            x += fm.horizontalAdvance(sep);
            painter.drawText(x, ty, m_host);
            x += fm.horizontalAdvance(m_host);
            const auto close = QStringLiteral(")");
            painter.drawText(x, ty, close);
            x += fm.horizontalAdvance(close);
        }

        if (!m_os.isEmpty()) {
            const auto sep = QStringLiteral("   —   ");
            painter.setPen(m_muted);
            painter.drawText(x, ty, sep);
            x += fm.horizontalAdvance(sep);
            painter.setPen(m_osColor);
            painter.drawText(x, ty, m_os);
        }

        if (!m_users.isEmpty()) {
            const auto label = QStringLiteral("altri utenti:  ");
            const int rx = w - fm.horizontalAdvance(m_users) - 10;
            painter.setPen(m_muted);
            painter.drawText(rx - fm.horizontalAdvance(label), ty, label);
            painter.setPen(m_usersColor);
            painter.drawText(rx, ty, m_users);
        }

        painter.setPen(m_border);
        painter.drawLine(0, h - 1, w, h - 1);
    }

private:
    QString m_name;
    QString m_group;
    QString m_host;
    QString m_os;
    QString m_users;
    QColor m_bg;
    QColor m_border;
    QColor m_muted;
    QColor m_nameColor;
    QColor m_osColor;
    QColor m_usersColor;
};

// Remmona ui/widgets/terminal_bars.py StatsBar.
class TerminalStatsBar : public QWidget {
public:
    explicit TerminalStatsBar(QWidget *parent = nullptr)
        : QWidget(parent) {
        setFixedHeight(28);
    }

    void applyTheme(const Palette &palette) {
        m_bg = QColor(palette.mantle);
        m_border = QColor(palette.surface0);
        m_label = QColor(palette.overlay0);
        m_sep = QColor(palette.surface0);
        m_barBg = QColor(palette.hoverRow);
        update();
    }

    void updateStats(const QVector<TerminalStatsSection> &sections) {
        m_sections = sections;
        for (const TerminalStatsSection &section : sections) {
            const QStringList parts = splitFirstWord(section.label);
            if (const QString metric = parts.isEmpty() ? QString() : parts.first();
                isSparkMetric(metric) && section.pct >= 0) {
                QVector<double> &history = m_history[metric];
                history.append(section.pct);
                while (history.size() > SparkSamples) {
                    history.removeFirst();
                }
            }
        }
        update();
    }

protected:
    void paintEvent(QPaintEvent * /*event*/) override {
        QPainter painter(this);
        const int w = width();
        const int h = height();

        painter.fillRect(0, 0, w, h, m_bg);

        if (m_sections.isEmpty()) {
            return;
        }

        const int n = m_sections.size();
        const double secW = static_cast<double>(w) / n;
        const QFontMetrics fm = painter.fontMetrics();
        constexpr int barH = 3;
        const int textH = h - barH;
        const int ty = (textH + fm.ascent() - fm.descent()) / 2;

        for (int i = 0; i < n; ++i) {
            const auto &[label, pct, color] = m_sections.at(i);
            const int x = pyRound(i * secW);
            const int sw = pyRound((i + 1) * secW) - x;

            painter.fillRect(x, h - barH, sw, barH, m_barBg);
            if (pct >= 0 && !color.isEmpty()) {
                painter.fillRect(x, h - barH, pyRound(sw * pct), barH, QColor(color));
            }

            if (i > 0) {
                painter.setPen(m_sep);
                painter.drawLine(x, 4, x, textH - 4);
            }

            const QStringList parts = splitFirstWord(label);
            const QString metric = parts.isEmpty() ? QString() : parts.first();
            const QString value = parts.size() > 1 ? QStringLiteral(" ") + parts.at(1) : QString();

            painter.setPen(m_label);
            painter.drawText(x + 8, ty, metric);

            const int valX = x + 8 + fm.horizontalAdvance(metric);
            painter.setPen(color.isEmpty() ? m_label : QColor(color));
            painter.drawText(valX, ty, value);

            // Sparkline in the right part of the section, when there is room.
            if (isSparkMetric(metric) && !color.isEmpty()) {
                const int textEnd = valX + fm.horizontalAdvance(value);
                const double sparkW = std::min(52.0, sw * 0.30);
                if (const double sparkX = x + sw - sparkW - 10.0; sparkX > textEnd + 8) {
                    drawSparkline(painter, metric, QColor(color), sparkX, 5.0, sparkW, static_cast<double>(textH - 10));
                }
            }
        }

        painter.setPen(m_border);
        painter.drawLine(0, 0, w, 0);
    }

private:
    // Last 60 samples; CPU on a fixed 0..1 scale, NET normalised on the
    // window's peak.
    static constexpr int SparkSamples = 60;

    static bool isSparkMetric(const QString &metric) {
        return metric == QStringLiteral("CPU") || metric == QStringLiteral("NET");
    }

    static bool isAutoScaled(const QString &metric) { return metric == QStringLiteral("NET"); }

    void drawSparkline(QPainter &painter, const QString &metric, const QColor &color, double x, double yTop, double w,
                       double h) const {
        const auto it = m_history.constFind(metric);
        if (it == m_history.constEnd() || it->size() < 2) {
            return;
        }
        QVector<double> values = *it;
        if (isAutoScaled(metric)) {
            const double peak = *std::ranges::max_element(values);
            if (peak <= 0) {
                return;
            }
            for (double &value : values) {
                value /= peak;
            }
        }

        const double step = w / (SparkSamples - 1);
        // Anchored right, grows towards the left.
        const double x0 = x + w - (step * (values.size() - 1));
        QPolygonF points;
        points.reserve(values.size() + 2);
        for (int i = 0; i < values.size(); ++i) {
            points.append(QPointF(x0 + (i * step), yTop + (h * (1.0 - std::min(1.0, values.at(i))))));
        }

        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        QColor fill(color);
        fill.setAlphaF(0.13F);
        QPolygonF area(points);
        area.append(QPointF(points.last().x(), yTop + h));
        area.append(QPointF(points.first().x(), yTop + h));
        painter.setPen(Qt::NoPen);
        painter.setBrush(fill);
        painter.drawPolygon(area);
        QColor line(color);
        line.setAlphaF(0.75F);
        painter.setPen(QPen(line, 1.2));
        painter.setBrush(Qt::NoBrush);
        painter.drawPolyline(points);
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawEllipse(points.last(), 1.6, 1.6);
        painter.restore();
    }

    QVector<TerminalStatsSection> m_sections;
    QHash<QString, QVector<double>> m_history;
    QColor m_bg;
    QColor m_border;
    QColor m_label;
    QColor m_sep;
    QColor m_barBg;
};

TerminalTab::TerminalTab(const ConnectionRecord &connection, const QString &password, const QString &passphrase,
                         const JumpHostRecord &jump, const Palette &palette, QWidget *parent)
    : QWidget(parent)
    , m_palette(palette) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_infoBar = new TerminalInfoBar(this);
    m_infoBar->setConnection(connection.name, QString(), connection.host);
    layout->addWidget(m_infoBar);

    m_statsBar = new TerminalStatsBar(this);
    m_statsBar->setVisible(false);
    layout->addWidget(m_statsBar);

    m_terminal = new TerminalWidget(connection, password, passphrase, jump, palette, this);
    layout->addWidget(m_terminal, 1);

    applyPalette(palette);

    m_statsTimer = new QTimer(this);
    m_statsTimer->setInterval(StatsIntervalMs);
    connect(m_statsTimer, &QTimer::timeout, this, [this] {
        if (!m_statsFetching) {
            fetchStats();
        }
    });
    m_usersTimer = new QTimer(this);
    m_usersTimer->setInterval(UsersIntervalMs);
    connect(m_usersTimer, &QTimer::timeout, this, [this] { fetchUsers(); });

    connect(m_terminal, &TerminalWidget::sessionEnded, this, &TerminalTab::sessionEnded);
    connect(m_terminal, &TerminalWidget::closeRequested, this, &TerminalTab::closeRequested);
    connect(m_terminal, &TerminalWidget::connectionFailed, this, &TerminalTab::connectionFailed);
    connect(m_terminal, &TerminalWidget::connectionUnreachable, this, &TerminalTab::connectionUnreachable);
    connect(m_terminal, &TerminalWidget::notification, this, &TerminalTab::notification);
    connect(m_terminal, &TerminalWidget::passphraseRequired, this, &TerminalTab::passphraseRequired);
    connect(m_terminal, &TerminalWidget::connectionStateChanged, this, [this](const bool connected) {
        if (connected) {
            startPolling();
        } else {
            stopPolling();
        }
        emit connectionStateChanged(connected);
    });
}

TerminalTab::~TerminalTab() {
    m_statsTimer->stop();
    m_usersTimer->stop();
}

void TerminalTab::start() const { m_terminal->start(); }

void TerminalTab::startShell(ScampiSsh *parent, const QString &directory) {
    m_childShell = true;
    m_terminal->startShell(parent, directory);
    // A shell that could not even start does not depend on its parent.
    m_parentSession = m_terminal->sshHandle() != nullptr ? parent : nullptr;
}

void TerminalTab::retryWithPassphrase(const QString &passphrase, const bool jumpHost) const {
    m_terminal->retryWithPassphrase(passphrase, jumpHost);
}

void TerminalTab::cancelPassphrasePrompt() const { m_terminal->cancelPassphrasePrompt(); }

qint64 TerminalTab::connectionId() const { return m_terminal->connectionId(); }

bool TerminalTab::isConnected() const { return m_terminal->isConnected(); }

qint64 TerminalTab::sessionStartedAt() const { return m_terminal->sessionStartedAt(); }

bool TerminalTab::usesTmux() const { return m_terminal->usesTmux(); }

void TerminalTab::setTmuxRequested(const bool requested) const { m_terminal->setTmuxRequested(requested); }

bool TerminalTab::tmuxRequested() const { return m_terminal->tmuxRequested(); }

ScampiSsh *TerminalTab::sshHandle() const { return m_terminal->sshHandle(); }

ConnectionRecord TerminalTab::connectionRecord() const { return m_terminal->connectionRecord(); }

QString TerminalTab::password() const { return m_terminal->password(); }

QString TerminalTab::passphrase() const { return m_terminal->passphrase(); }

JumpHostRecord TerminalTab::jumpHost() const { return m_terminal->jumpHost(); }

bool TerminalTab::isChildShell() const { return m_childShell; }

ScampiSsh *TerminalTab::parentSession() const { return m_parentSession; }

void TerminalTab::detachParentSession() { m_parentSession = nullptr; }

void TerminalTab::setConnectionGroup(const QString &group) const { m_infoBar->setGroup(group); }

void TerminalTab::setTerminalOptions(const TerminalOptions &options) const { m_terminal->setTerminalOptions(options); }

void TerminalTab::setTerminalFont(const QFont &font) const { m_terminal->setTerminalFont(font); }

void TerminalTab::setColorSource(const TerminalColorSource source, const QString &scheme) const {
    m_terminal->setColorSource(source, scheme);
}

void TerminalTab::applyPalette(const Palette &palette) {
    m_palette = palette;
    m_infoBar->applyTheme(palette);
    m_statsBar->applyTheme(palette);
    m_terminal->applyPalette(palette);
}

void TerminalTab::startPolling() {
    // Remmona _start_stats_polling / _start_users_polling / _fetch_os.
    m_statsFetching = false;
    m_statsBar->updateStats(
        {TerminalStatsSection{.label = QStringLiteral("raccolta dati…"), .pct = -1.0, .color = QString()}});
    m_statsBar->setVisible(true);
    fetchStats();
    m_statsTimer->start();
    fetchUsers();
    m_usersTimer->start();
    fetchOs();
}

void TerminalTab::stopPolling() const {
    m_statsTimer->stop();
    m_usersTimer->stop();
    m_statsBar->setVisible(false);
}

QCoro::Task<> TerminalTab::fetchStats() {
    m_statsFetching = true;
    const QPointer<TerminalTab> self(this);
    const RemoteResult result = co_await runRemote(QString::fromUtf8(StatsCommand));
    if (self.isNull()) {
        co_return;
    }
    m_statsFetching = false;
    if (!result.error.isEmpty() || result.output.isEmpty()) {
        co_return;
    }
    if (const QVector<TerminalStatsSection> sections = parseStats(result.output, m_palette, m_netPrevRx, m_netPrevTx);
        !sections.isEmpty()) {
        m_statsBar->updateStats(sections);
    }
}

QCoro::Task<> TerminalTab::fetchUsers() {
    const QPointer<TerminalTab> self(this);
    const RemoteResult result = co_await runRemote(QString::fromUtf8(UsersCommand));
    if (self.isNull() || !result.error.isEmpty()) {
        co_return;
    }
    QStringList names;
    for (const QStringList lines = result.output.split(QLatin1Char('\n')); const QString &line : lines) {
        if (const QString name = line.trimmed(); !name.isEmpty()) {
            names.append(name);
        }
    }
    m_infoBar->setUsers(names.join(QStringLiteral(", ")));
}

QCoro::Task<> TerminalTab::fetchOs() {
    const QPointer<TerminalTab> self(this);
    const RemoteResult result = co_await runRemote(QString::fromUtf8(OsCommand));
    if (self.isNull() || !result.error.isEmpty()) {
        co_return;
    }
    if (const QString trimmed = result.output.trimmed(); !trimmed.isEmpty()) {
        if (const QString os = trimmed.split(QLatin1Char('\n')).first().trimmed(); !os.isEmpty()) {
            m_infoBar->setOs(os);
        }
    }
}

QCoro::Task<RemoteResult> TerminalTab::runRemote(const QString command) {
    RemoteResult result;
    ScampiSsh *session = m_terminal->sshHandle();
    if (session == nullptr || !m_terminal->isConnected()) {
        result.error = QStringLiteral("sessione non attiva");
        co_return result;
    }
    const Result<QString> response = co_await sshExec(session, command);
    if (response.ok) {
        result.output = response.value;
    } else {
        result.error = response.error;
    }
    co_return result;
}
