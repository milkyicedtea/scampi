#pragma once

#include <QDialog>

#include "rust_bridge.hpp"

class QLineEdit;
class QListWidget;

class CommandPaletteDialog : public QDialog {
    Q_OBJECT

public:
    CommandPaletteDialog(Snapshot snapshot, QWidget *parent = nullptr);
    [[nodiscard]] qint64 selectedConnectionId() const;

private:
    void applyFilter(const QString &query);

    QLineEdit *m_search = nullptr;
    QListWidget *m_list = nullptr;
    Snapshot m_snapshot;
};
