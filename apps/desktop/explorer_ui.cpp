#include "explorer_widget.hpp"

#include <QAction>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QToolButton>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <numeric>

namespace {

constexpr int kTransferProgressIntervalMs = 50;
constexpr int kTransferColumnMinimumWidth = 64;

SftpPane otherPane(const SftpPane pane) { return pane == SftpPane::Local ? SftpPane::Remote : SftpPane::Local; }

} // namespace

int ExplorerWidget::transferColumnsWidth() const {
    // Narrower than this the table scrolls sideways.
    return std::max(m_transferTable->viewport()->width(), kTransferColumnMinimumWidth * TransferColumnCount);
}

// Splits `width` between the columns from `first` on, in proportion to their shares.
void ExplorerWidget::layoutTransferColumns(const int first, int width) {
    const QScopedValueRollback guard(m_layingOutTransferColumns, true);
    std::array<int, TransferColumnCount> columns{};
    std::iota(columns.begin(), columns.end(), 0);
    // Smallest share first: columns held at the minimum width take their space
    // before the wider ones split what is left, and the last one gets the rounding.
    std::stable_sort(columns.begin() + first, columns.end(),
                     [this](const int a, const int b) { return m_transferShares.at(a) < m_transferShares.at(b); });
    double shares = std::accumulate(m_transferShares.begin() + first, m_transferShares.end(), 0.0);
    for (int i = first; i < TransferColumnCount; ++i) {
        const int column = columns.at(i);
        const double share = m_transferShares.at(column);
        const int size = i == TransferColumnCount - 1
            ? width
            : std::max(kTransferColumnMinimumWidth, qRound(width * share / shares));
        m_transferTable->setColumnWidth(column, size);
        width -= size;
        shares -= share;
    }
}

// The columns right of a dragged one absorb the change, so its edge follows the mouse.
void ExplorerWidget::transferColumnResized(const int column, const int size) {
    if (m_layingOutTransferColumns) {
        return;
    }
    const int width = transferColumnsWidth();
    const int left = m_transferTable->horizontalHeader()->sectionPosition(column);
    const int following = TransferColumnCount - column - 1;
    if (following == 0) {
        layoutTransferColumns(column, width - left);
        return;
    }
    const int accepted =
        std::clamp(size, kTransferColumnMinimumWidth, width - left - (following * kTransferColumnMinimumWidth));
    const int rest = width - left - accepted;
    for (int i = 0; i < column; ++i) {
        m_transferShares.at(i) = static_cast<double>(m_transferTable->columnWidth(i)) / width;
    }
    m_transferShares.at(column) = static_cast<double>(accepted) / width;
    // Scaled rather than measured, so columns squeezed to the minimum keep
    // their relative widths when the drag goes back.
    const double scale = static_cast<double>(rest) / width /
        std::accumulate(m_transferShares.begin() + column + 1, m_transferShares.end(), 0.0);
    for (int i = column + 1; i < TransferColumnCount; ++i) {
        m_transferShares.at(i) *= scale;
    }
    {
        const QScopedValueRollback guard(m_layingOutTransferColumns, true);
        m_transferTable->setColumnWidth(column, accepted);
    }
    layoutTransferColumns(column + 1, rest);
}

void ExplorerWidget::applyIcons() {
    const Palette &p = m_palette;
    m_upload->setIcon(icon(QStringLiteral("upload")));
    m_download->setIcon(icon(QStringLiteral("download")));
    if (m_rsyncOptions != nullptr) {
        m_rsyncOptions->setIcon(icon(QStringLiteral("ellipsis-vertical")));
        m_rsyncOptions->setStyleSheet(
            QStringLiteral("QToolButton { background-color: %1; border: 1px solid %2; border-radius: 6px;"
                           " padding: 0px; }"
                           " QToolButton:hover { background-color: %2; }"
                           " QToolButton:disabled { background-color: %3; border-color: %1; }"
                           " QToolButton::menu-indicator { image: none; width: 0px; }")
                .arg(p.surface0, p.surface1, p.mantle));
    }
    // Square icon buttons matching the app's QPushButton look; the split search
    // button keeps a narrow arrow segment for its «Ricerca speculare» menu.
    const QString style = QStringLiteral("QToolButton { background-color: %1; border: 1px solid %2; border-radius: 6px;"
                                         " padding: 0px; }"
                                         " QToolButton:hover { background-color: %2; }"
                                         " QToolButton:checked { background-color: %2; border-color: %3; }"
                                         " QToolButton:disabled { background-color: %4; border-color: %1; }"
                                         " QToolButton::menu-indicator { image: none; width: 0px; }"
                                         " QToolButton[popupMode=\"1\"] { padding-right: 12px; }"
                                         " QToolButton::menu-button { border: none; border-left: 1px solid %2;"
                                         " width: 12px; }")
                              .arg(p.surface0, p.surface1, p.blue, p.mantle);
    for (const SftpPane pane : {SftpPane::Local, SftpPane::Remote}) {
        const PaneUi &ui = paneUi(pane);
        ui.up->setIcon(icon(QStringLiteral("corner-left-up")));
        ui.refresh->setIcon(icon(QStringLiteral("refresh")));
        ui.create->setIcon(icon(QStringLiteral("plus")));
        ui.search->setIcon(icon(QStringLiteral("search")));
        ui.terminal->setIcon(icon(QStringLiteral("terminal")));
        ui.container->setStyleSheet(style);
    }
}

void ExplorerWidget::setupUi(const QString &title) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *toolbar = new QWidget(this);
    auto *toolbarLayout = new QHBoxLayout(toolbar);
    toolbarLayout->setContentsMargins(8, 5, 8, 5);
    toolbarLayout->setSpacing(6);
    auto *label = new QLabel(title, toolbar);
    label->setStyleSheet(QStringLiteral("font-weight: bold;"));
    toolbarLayout->addWidget(label);
    toolbarLayout->addStretch();

    m_upload = new QPushButton(QStringLiteral("Carica"), toolbar);
    m_upload->setToolTip(QStringLiteral("Carica la selezione locale nella cartella remota"));
    m_download = new QPushButton(QStringLiteral("Scarica"), toolbar);
    m_download->setToolTip(QStringLiteral("Scarica la selezione remota nella cartella locale"));
    toolbarLayout->addWidget(m_upload);
    toolbarLayout->addWidget(m_download);
    toolbarLayout->addSpacing(8);
    toolbarLayout->addWidget(new QLabel(QStringLiteral("Protocollo:"), toolbar));
    m_protocolCombo = new QComboBox(toolbar);
    m_protocolCombo->setObjectName(QStringLiteral("explorerProtocol"));
    m_protocolCombo->addItem(QStringLiteral("SFTP"), static_cast<int>(ExplorerTransferProtocol::Sftp));
    m_protocolCombo->addItem(QStringLiteral("rsync"), static_cast<int>(ExplorerTransferProtocol::Rsync));
    toolbarLayout->addWidget(m_protocolCombo);
    toolbarLayout->addWidget(new QLabel(QStringLiteral("Symlink:"), toolbar));
    m_symlinks = new QComboBox(toolbar);
    m_symlinks->addItem(QStringLiteral("Salta"), false);
    m_symlinks->addItem(QStringLiteral("Segui"), true);
    toolbarLayout->addWidget(m_symlinks);

    m_sftpOptions = new QWidget(toolbar);
    m_sftpOptions->setObjectName(QStringLiteral("explorerSftpOptions"));
    auto *sftpOptionsLayout = new QHBoxLayout(m_sftpOptions);
    sftpOptionsLayout->setContentsMargins(0, 0, 0, 0);
    sftpOptionsLayout->setSpacing(6);
    sftpOptionsLayout->addWidget(new QLabel(QStringLiteral("Trasferimenti:"), m_sftpOptions));
    m_policy = new QComboBox(m_sftpOptions);
    m_policy->addItem(QStringLiteral("Seriale"), 1);
    m_policy->addItem(QStringLiteral("Parallelo (2)"), 2);
    sftpOptionsLayout->addWidget(m_policy);
    toolbarLayout->addWidget(m_sftpOptions);

    m_rsyncOptions = new QToolButton(toolbar);
    m_rsyncOptions->setObjectName(QStringLiteral("explorerRsyncOptions"));
    m_rsyncOptions->setToolTip(QStringLiteral("Opzioni rsync"));
    m_rsyncOptions->setIconSize(QSize(16, 16));
    m_rsyncOptions->setFixedSize(32, 32);
    m_rsyncOptions->setPopupMode(QToolButton::InstantPopup);
    auto *rsyncMenu = new QMenu(m_rsyncOptions);
    rsyncMenu->setObjectName(QStringLiteral("explorerRsyncMenu"));
    rsyncMenu->setToolTipsVisible(true);
    m_rsyncArchive = rsyncMenu->addAction(QStringLiteral("Archivio (-a)"));
    m_rsyncArchive->setObjectName(QStringLiteral("explorerRsyncArchive"));
    m_rsyncArchive->setCheckable(true);
    m_rsyncArchive->setChecked(true);
    m_rsyncArchive->setToolTip(QStringLiteral("Preserva permessi, orari e link"));
    m_rsyncCompress = rsyncMenu->addAction(QStringLiteral("Comprimi (-z)"));
    m_rsyncCompress->setObjectName(QStringLiteral("explorerRsyncCompress"));
    m_rsyncCompress->setCheckable(true);
    m_rsyncDelete = rsyncMenu->addAction(QStringLiteral("Elimina extra (--delete)"));
    m_rsyncDelete->setObjectName(QStringLiteral("explorerRsyncDelete"));
    m_rsyncDelete->setCheckable(true);
    m_rsyncDelete->setToolTip(QStringLiteral("Solo per cartelle: rimuove i file non presenti nella sorgente"));
    m_rsyncOptions->setMenu(rsyncMenu);
    toolbarLayout->addWidget(m_rsyncOptions);
    m_rsyncOptions->hide();
    layout->addWidget(toolbar);

    // Shared by both panes' search buttons: typing in one filter mirrors into the other.
    m_mirrorSearch = new QAction(QStringLiteral("Ricerca speculare (entrambi i pannelli)"), this);
    m_mirrorSearch->setObjectName(QStringLiteral("sftpMirrorSearch"));
    m_mirrorSearch->setCheckable(true);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setObjectName(QStringLiteral("sftpPanesSplitter"));
    splitter->addWidget(buildPane(SftpPane::Local, splitter));
    splitter->addWidget(buildPane(SftpPane::Remote, splitter));
    splitter->setSizes({500, 500});

    m_transferPanel = new QWidget(this);
    m_transferPanel->setObjectName(QStringLiteral("sftpTransferPanel"));
    auto *transferLayout = new QVBoxLayout(m_transferPanel);
    transferLayout->setContentsMargins(8, 4, 8, 4);
    transferLayout->setSpacing(4);
    auto *transferHeader = new QHBoxLayout();
    m_transferSummary = new QLabel(QStringLiteral("Trasferimenti"), m_transferPanel);
    transferHeader->addWidget(m_transferSummary);
    transferHeader->addStretch();
    m_cancelSelected = new QPushButton(QStringLiteral("Annulla selezionato"), m_transferPanel);
    m_cancelAll = new QPushButton(QStringLiteral("Annulla tutto"), m_transferPanel);
    m_cancelSelected->setEnabled(false);
    m_cancelAll->setEnabled(false);
    transferHeader->addWidget(m_cancelSelected);
    transferHeader->addWidget(m_cancelAll);
    transferLayout->addLayout(transferHeader);

    m_transferTable = new QTableWidget(0, TransferColumnCount, m_transferPanel);
    m_transferTable->setObjectName(QStringLiteral("sftpTransferTable"));
    m_transferTable->setHorizontalHeaderLabels({
        QStringLiteral("Direzione"),
        QStringLiteral("File"),
        QStringLiteral("Progresso"),
        QStringLiteral("Velocità"),
        QStringLiteral("Stato"),
        QStringLiteral("Inizio"),
        QStringLiteral("Fine"),
    });
    m_transferTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_transferTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_transferTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_transferTable->verticalHeader()->setVisible(false);
    QHeaderView *transferHeaderView = m_transferTable->horizontalHeader();
    transferHeaderView->setSectionResizeMode(QHeaderView::Interactive);
    transferHeaderView->setStretchLastSection(false);
    transferHeaderView->setMinimumSectionSize(kTransferColumnMinimumWidth);
    connect(transferHeaderView, &QHeaderView::sectionResized, this,
            [this](const int column, int, const int size) { transferColumnResized(column, size); });
    // The viewport also narrows when the vertical scroll bar appears.
    m_transferTable->viewport()->installEventFilter(this);
    transferLayout->addWidget(m_transferTable);

    m_transferPollTimer = new QTimer(this);
    m_transferPollTimer->setSingleShot(true);
    m_transferPollTimer->setInterval(kTransferProgressIntervalMs);
    connect(m_transferPollTimer, &QTimer::timeout, this, &ExplorerWidget::pollTransfers);

    m_splitter = new QSplitter(Qt::Vertical, this);
    m_splitter->setObjectName(QStringLiteral("sftpTransferSplitter"));
    m_splitter->addWidget(splitter);
    m_splitter->addWidget(m_transferPanel);
    m_splitter->setStretchFactor(0, 1);
    m_splitter->setStretchFactor(1, 0);
    m_splitter->setCollapsible(0, false);
    m_splitter->setCollapsible(1, false);
    m_splitter->setSizes({500, 180});
    m_transferPanel->hide();
    layout->addWidget(m_splitter, 1);

    m_status = new QLabel(QStringLiteral("Pronto"), this);
    m_status->setStyleSheet(QStringLiteral("padding: 4px 8px;"));
    layout->addWidget(m_status);

    connect(m_upload, &QPushButton::clicked, this, [this] { transferSelection(SftpPane::Local); });
    connect(m_download, &QPushButton::clicked, this, [this] { transferSelection(SftpPane::Remote); });
    connect(m_mirrorSearch, &QAction::toggled, this, [this](const bool mirrored) {
        if (!mirrored) {
            return;
        }
        const PaneUi &source = paneUi(m_activePane);
        PaneUi &target = paneUi(otherPane(m_activePane));
        target.search->setChecked(source.search->isChecked());
        target.filter->setText(source.filter->text());
    });
    // Only user clicks are reported, so applying the saved value doesn't write it back.
    connect(m_mirrorSearch, &QAction::triggered, this, &ExplorerWidget::mirrorSearchChanged);
    connect(m_protocolCombo, &QComboBox::currentIndexChanged, this, [this](const int index) {
        m_protocol = static_cast<ExplorerTransferProtocol>(m_protocolCombo->itemData(index).toInt());
        updateProtocolOptions();
    });
    connect(m_policy, &QComboBox::currentIndexChanged, this, [this](int) {
        m_concurrency = m_policy->currentData().toInt();
        startNextTransfers();
    });
    connect(m_cancelSelected, &QPushButton::clicked, this, &ExplorerWidget::cancelSelectedTransfer);
    connect(m_cancelAll, &QPushButton::clicked, this, &ExplorerWidget::cancelAllTransfers);
    connect(m_transferTable, &QTableWidget::itemSelectionChanged, this,
            [this] { m_cancelSelected->setEnabled(!m_transferTable->selectedItems().isEmpty()); });

    applyIcons();
    updateProtocolOptions();
}
