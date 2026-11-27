#include "tunnel_dialog.hpp"

#include <QClipboard>
#include <QComboBox>
#include <QFormLayout>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>

TunnelDialog::TunnelDialog(const QVector<TunnelTarget> &targets, QWidget *parent)
    : QDialog(parent)
    , m_targets(targets) {
    setWindowTitle(QStringLiteral("Tunnel SSH"));
    setMinimumSize(780, 440);
    setModal(true);
    setupUi();
    refreshTable();
    restoreTunnels();

    m_statsTimer = new QTimer(this);
    m_statsTimer->setInterval(500);
    connect(m_statsTimer, &QTimer::timeout, this, &TunnelDialog::refreshTraffic);
    m_statsTimer->start();
}

namespace {

QString formatBytes(const quint64 value) {
    if (value < 1024) {
        return QStringLiteral("%1 B").arg(value);
    }
    if (value < 1024ULL * 1024) {
        return QStringLiteral("%1 KB").arg(value / 1024.0, 0, 'f', 1);
    }
    if (value < 1024ULL * 1024 * 1024) {
        return QStringLiteral("%1 MB").arg(value / 1024.0 / 1024.0, 0, 'f', 1);
    }
    return QStringLiteral("%1 GB").arg(value / 1024.0 / 1024.0 / 1024.0, 0, 'f', 1);
}

} // namespace

void TunnelDialog::setupUi() {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);

    auto *form = new QFormLayout();
    m_target = new QComboBox(this);
    for (const auto &[name, session] : std::as_const(m_targets)) {
        m_target->addItem(name);
    }
    form->addRow(QStringLiteral("Connessione SSH:"), m_target);

    auto *address = new QHBoxLayout();
    m_localPort = new QSpinBox(this);
    m_localPort->setRange(0, 65535);
    m_localPort->setValue(8080);
    m_localPort->setSpecialValueText(QStringLiteral("automatica"));
    address->addWidget(new QLabel(QStringLiteral("Locale:"), this));
    address->addWidget(m_localPort);
    m_remoteHost = new QLineEdit(QStringLiteral("localhost"), this);
    address->addWidget(new QLabel(QStringLiteral("→"), this));
    address->addWidget(m_remoteHost, 1);
    m_remotePort = new QSpinBox(this);
    m_remotePort->setRange(1, 65535);
    m_remotePort->setValue(80);
    address->addWidget(new QLabel(QStringLiteral(":"), this));
    address->addWidget(m_remotePort);
    form->addRow(QStringLiteral("Destinazione:"), address);

    m_description = new QLineEdit(this);
    m_description->setPlaceholderText(QStringLiteral("Descrizione opzionale"));
    form->addRow(QStringLiteral("Descrizione:"), m_description);
    layout->addLayout(form);

    auto *addButton = new QPushButton(QStringLiteral("Aggiungi tunnel"), this);
    layout->addWidget(addButton, 0, Qt::AlignLeft);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(6);
    m_table->setHorizontalHeaderLabels({
        QStringLiteral("Locale"),
        QStringLiteral("Remoto"),
        QStringLiteral("RX"),
        QStringLiteral("TX"),
        QStringLiteral("Descrizione"),
        QStringLiteral("Connessione"),
    });
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    layout->addWidget(m_table, 1);

    m_status = new QLabel(QStringLiteral("I tunnel restano attivi finché la sessione SSH è aperta."), this);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    auto *buttons = new QHBoxLayout();
    auto *copy = new QPushButton(QStringLiteral("Copia porta"), this);
    auto *remove = new QPushButton(QStringLiteral("Rimuovi"), this);
    auto *close = new QPushButton(QStringLiteral("Chiudi"), this);
    buttons->addWidget(copy);
    buttons->addWidget(remove);
    buttons->addStretch();
    buttons->addWidget(close);
    layout->addLayout(buttons);

    connect(addButton, &QPushButton::clicked, this, &TunnelDialog::addTunnel);
    connect(copy, &QPushButton::clicked, this, &TunnelDialog::copyPort);
    connect(remove, &QPushButton::clicked, this, &TunnelDialog::removeTunnel);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);

    if (m_targets.isEmpty()) {
        addButton->setEnabled(false);
        m_status->setText(QStringLiteral("Nessuna sessione SSH attiva."));
    }
}

QCoro::Task<> TunnelDialog::addTunnel() {
    if (m_busy) {
        co_return;
    }
    const int index = m_target->currentIndex();
    if (index < 0 || index >= m_targets.size()) {
        co_return;
    }
    const QString host = m_remoteHost->text().trimmed();
    if (host.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Tunnel"), QStringLiteral("Inserisci un host remoto."));
        co_return;
    }
    m_busy = true;
    m_status->setText(QStringLiteral("Creazione del tunnel…"));
    const QPointer<TunnelDialog> self(this);
    const Result<int> created =
        co_await createTunnel(m_targets[index].session, m_localPort->value(), host, m_remotePort->value());
    if (self.isNull()) {
        co_return;
    }
    m_busy = false;
    const int localPort = created.ok ? created.value : -1;
    if (localPort <= 0) {
        m_status->setText(QStringLiteral("Tunnel non creato."));
        QMessageBox::critical(this, QStringLiteral("Errore tunnel"),
                              created.ok ? QStringLiteral("Porta locale non valida.") : created.error);
        co_return;
    }
    m_entries.append(TunnelEntry{
        .session = m_targets[index].session,
        .targetName = m_targets[index].name,
        .localPort = localPort,
        .remoteHost = host,
        .remotePort = m_remotePort->value(),
        .description = m_description->text().trimmed(),
    });
    refreshTable();
    co_await persistTunnels();
    if (self.isNull()) {
        co_return;
    }
    m_status->setText(
        QStringLiteral("Tunnel attivo su localhost:%1 → %2:%3").arg(localPort).arg(host).arg(m_remotePort->value()));
}

void TunnelDialog::copyPort() const {
    const int row = m_table->currentRow();
    if (row < 0 || row >= m_entries.size()) {
        m_status->setText(QStringLiteral("Seleziona un tunnel."));
        return;
    }
    const QString port = QString::number(m_entries.at(row).localPort);
    QGuiApplication::clipboard()->setText(port);
    m_status->setText(QStringLiteral("Porta %1 copiata.").arg(port));
}

QCoro::Task<> TunnelDialog::removeTunnel() {
    if (m_busy) {
        co_return;
    }
    const int row = m_table->currentRow();
    if (row < 0 || row >= m_entries.size()) {
        co_return;
    }
    m_busy = true;
    m_status->setText(QStringLiteral("Chiusura del tunnel…"));
    const QPointer<TunnelDialog> self(this);
    const Result<bool> stopped = co_await stopTunnel(m_entries.at(row).session, m_entries.at(row).localPort);
    if (self.isNull()) {
        co_return;
    }
    m_busy = false;
    if (!stopped.ok || !stopped.value) {
        m_status->setText(QStringLiteral("Tunnel non rimosso."));
        QMessageBox::warning(this, QStringLiteral("Tunnel"), QStringLiteral("Impossibile fermare il tunnel."));
        co_return;
    }
    m_entries.removeAt(row);
    refreshTable();
    co_await persistTunnels();
    if (self.isNull()) {
        co_return;
    }
    m_status->setText(QStringLiteral("Tunnel rimosso."));
}

QCoro::Task<> TunnelDialog::restoreTunnels() {
    const SettingsRecord settings = loadSettings();
    int restored = 0;
    QString lastError;
    const QPointer<TunnelDialog> self(this);
    for (const auto &saved : settings.savedTunnels) {
        auto [targetName, localPort, remoteHost, remotePort, description] = saved;
        int targetIndex = -1;
        for (int i = 0; i < m_targets.size(); ++i) {
            if (m_targets.at(i).name == targetName) {
                targetIndex = i;
                break;
            }
        }
        if (targetIndex < 0) {
            continue;
        }
        const Result<int> created =
            co_await createTunnel(m_targets.at(targetIndex).session, localPort, remoteHost, remotePort);
        if (self.isNull()) {
            co_return;
        }
        if (!created.ok || created.value <= 0) {
            lastError = created.ok ? QStringLiteral("porta non valida") : created.error;
            continue;
        }
        localPort = created.value;
        m_entries.append(TunnelEntry{
            .session = m_targets.at(targetIndex).session,
            .targetName = m_targets.at(targetIndex).name,
            .localPort = localPort,
            .remoteHost = remoteHost,
            .remotePort = remotePort,
            .description = description,
        });
        restored++;
    }
    if (restored > 0) {
        refreshTable();
        m_status->setText(QStringLiteral("%1 tunnel ripristinati.").arg(restored));
    } else if (!lastError.isEmpty()) {
        m_status->setText(QStringLiteral("Tunnel non ripristinati: %1").arg(lastError));
    }
}

QCoro::Task<> TunnelDialog::persistTunnels() {
    QJsonArray tunnels;
    for (const TunnelEntry &entry : std::as_const(m_entries)) {
        tunnels.append(QJsonObject{
            {QStringLiteral("target_name"), entry.targetName},
            {QStringLiteral("local_port"), entry.localPort},
            {QStringLiteral("remote_host"), entry.remoteHost},
            {QStringLiteral("remote_port"), entry.remotePort},
            {QStringLiteral("description"), entry.description},
        });
    }
    const QPointer<TunnelDialog> self(this);
    const Result<bool> saved = co_await bridge::saveSettings(QJsonObject{{QStringLiteral("saved_tunnels"), tunnels}});
    if (self.isNull() || saved.ok) {
        co_return;
    }
    m_status->setText(QStringLiteral("Impossibile salvare i tunnel: %1").arg(saved.error));
}

void TunnelDialog::refreshTable() const {
    m_table->setRowCount(m_entries.size());
    for (int row = 0; row < m_entries.size(); ++row) {
        const TunnelEntry &entry = m_entries.at(row);
        m_table->setItem(row, 0, new QTableWidgetItem(QString::number(entry.localPort)));
        m_table->setItem(row, 1,
                         new QTableWidgetItem(QStringLiteral("%1:%2").arg(entry.remoteHost).arg(entry.remotePort)));
        m_table->setItem(row, 2, new QTableWidgetItem(formatBytes(entry.bytesIn)));
        m_table->setItem(row, 3, new QTableWidgetItem(formatBytes(entry.bytesOut)));
        m_table->setItem(row, 4, new QTableWidgetItem(entry.description));
        m_table->setItem(row, 5, new QTableWidgetItem(entry.targetName));
    }
    m_table->resizeColumnsToContents();
    m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
}

void TunnelDialog::refreshTraffic() {
    for (int row = 0; row < m_entries.size() && row < m_table->rowCount(); ++row) {
        TunnelEntry &entry = m_entries[row];
        const auto [bytesIn, bytesOut] = tunnelStats(entry.session, entry.localPort);
        entry.bytesIn = bytesIn;
        entry.bytesOut = bytesOut;
        if (m_table->item(row, 2) == nullptr) {
            m_table->setItem(row, 2, new QTableWidgetItem());
        }
        if (m_table->item(row, 3) == nullptr) {
            m_table->setItem(row, 3, new QTableWidgetItem());
        }
        m_table->item(row, 2)->setText(formatBytes(entry.bytesIn));
        m_table->item(row, 3)->setText(formatBytes(entry.bytesOut));
    }
}
