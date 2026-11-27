#include "command_palette.hpp"

#include <QLineEdit>
#include <QListWidget>
#include <QVBoxLayout>
#include <utility>

CommandPaletteDialog::CommandPaletteDialog(Snapshot snapshot, QWidget *parent)
    : QDialog(parent)
    , m_snapshot(std::move(snapshot)) {
    setWindowTitle(QStringLiteral("Comando rapido"));
    setMinimumSize(520, 380);
    setModal(true);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    m_search = new QLineEdit(this);
    m_search->setPlaceholderText(QStringLiteral("Cerca e connetti…"));
    m_search->setClearButtonEnabled(true);
    layout->addWidget(m_search);

    m_list = new QListWidget(this);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    layout->addWidget(m_list, 1);

    for (const ConnectionRecord &connection : std::as_const(m_snapshot.connections)) {
        auto *item = new QListWidgetItem(m_list);
        item->setText(QStringLiteral("%1  —  %2@%3:%4")
                          .arg(connection.name, connection.username, connection.host)
                          .arg(connection.port));
        item->setData(Qt::UserRole, connection.id);
        item->setToolTip(QStringLiteral("%1 (%2)").arg(connection.connectionType.toUpper(),
                                                       connection.group >= 0
                                                           ? QStringLiteral("gruppo %1").arg(connection.group)
                                                           : QStringLiteral("senza gruppo")));
    }
    if (m_list->count() > 0) {
        m_list->setCurrentRow(0);
    }

    connect(m_search, &QLineEdit::textChanged, this, &CommandPaletteDialog::applyFilter);
    connect(m_search, &QLineEdit::returnPressed, this, [this] {
        if (m_list->currentItem() != nullptr) {
            accept();
        }
    });
    connect(m_list, &QListWidget::itemActivated, this, [this](QListWidgetItem *) { accept(); });

    m_search->setFocus();
}

qint64 CommandPaletteDialog::selectedConnectionId() const {
    const QListWidgetItem *item = m_list->currentItem();
    return item != nullptr ? item->data(Qt::UserRole).toLongLong() : 0;
}

void CommandPaletteDialog::applyFilter(const QString &query) {
    const QStringList tokens = query.toLower().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QListWidgetItem *firstVisible = nullptr;
    for (int i = 0; i < m_list->count(); ++i) {
        QListWidgetItem *item = m_list->item(i);
        const QString haystack = item->text().toLower();
        bool matches = true;
        for (const QString &token : tokens) {
            if (!haystack.contains(token)) {
                matches = false;
                break;
            }
        }
        item->setHidden(!matches);
        if (matches && firstVisible == nullptr) {
            firstVisible = item;
        }
    }
    if (firstVisible != nullptr) {
        m_list->setCurrentItem(firstVisible);
    }
}
