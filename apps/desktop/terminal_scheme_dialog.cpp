#include "terminal_scheme_dialog.h"

#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QVBoxLayout>

#include "terminal_schemes.h"

namespace {

QColor colorOf(uint32_t value) {
    return QColor(static_cast<int>((value >> 16) & 0xff),
                  static_cast<int>((value >> 8) & 0xff),
                  static_cast<int>(value & 0xff));
}

} // namespace

class SchemePreview : public QWidget {
public:
    explicit SchemePreview(const Palette &palette, QWidget *parent = nullptr)
        : QWidget(parent), m_palette(palette) {
        setMinimumHeight(96);
        setAutoFillBackground(false);
    }

    void setScheme(const TerminalScheme *scheme) {
        m_scheme = scheme;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRect area = rect().adjusted(0, 0, -1, -1);
        if (m_scheme == nullptr) {
            painter.fillRect(area, QColor(m_palette.mantle));
            painter.setPen(QColor(m_palette.overlay0));
            painter.drawText(area, Qt::AlignCenter, QStringLiteral("Nessun schema"));
            return;
        }
        const QColor background = colorOf(m_scheme->background);
        const QColor foreground = colorOf(m_scheme->foreground);
        painter.fillRect(area, background);
        QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        mono.setPointSize(10);
        painter.setFont(mono);
        painter.setPen(foreground);
        const QRect textArea = area.adjusted(10, 6, -10, -6);
        const QFontMetricsF metrics(mono);
        const auto drawRun = [&](qreal &x, qreal baseline, const QString &text,
                                 const QColor &color) {
        const auto drawRun = [&](qreal &x, qreal baseline, const QString &text, const QColor &color) {
            painter.setPen(color);
            painter.drawText(QPointF(x, baseline), text);
            x += metrics.horizontalAdvance(text);
        };
        qreal x = textArea.left();
        const qreal firstBaseline = textArea.top() + metrics.ascent();
        drawRun(x, firstBaseline, QStringLiteral("user@host"), colorOf(m_scheme->ansi[2]));
        drawRun(x, firstBaseline, QStringLiteral(" ~ "), foreground);
        drawRun(x, firstBaseline, QStringLiteral("$"), colorOf(m_scheme->ansi[1]));
        drawRun(x, firstBaseline, QStringLiteral(" ls"), foreground);

        x = textArea.left();
        const qreal secondBaseline = firstBaseline + metrics.height();
        drawRun(x, secondBaseline, QStringLiteral("drwxr-xr-x"),
                colorOf(m_scheme->ansi[4]));
        drawRun(x, secondBaseline, QStringLiteral("drwxr-xr-x"), colorOf(m_scheme->ansi[4]));
        drawRun(x, secondBaseline, QStringLiteral("  "), foreground);
        drawRun(x, secondBaseline, QStringLiteral("projects"), colorOf(m_scheme->ansi[2]));
        drawRun(x, secondBaseline, QStringLiteral("  notes.txt"), foreground);
        const int swatchWidth = area.width() / 16;
        const int top = area.bottom() - 22;
        for (int i = 0; i < 16; ++i) {
            const QRect swatch(i * swatchWidth, top, swatchWidth, 20);
            painter.fillRect(swatch, colorOf(m_scheme->ansi[static_cast<size_t>(i)]));
        }
        painter.setPen(QColor(0, 0, 0, 90));
        painter.drawRect(area);
    }

private:
    Palette m_palette;
    const TerminalScheme *m_scheme = nullptr;
};

TerminalSchemeDialog::TerminalSchemeDialog(const Palette &palette, const QString &current, QWidget *parent)
    : QDialog(parent)
    , m_palette(palette) {
    setWindowTitle(QStringLiteral("Schema colori del terminale"));
    resize(640, 480);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    m_filter = new QLineEdit(this);
    m_filter->setPlaceholderText(QStringLiteral("Filtra per nome…"));
    m_filter->setClearButtonEnabled(true);
    layout->addWidget(m_filter);

    auto *body = new QHBoxLayout();
    m_list = new QListWidget(this);
    m_list->setUniformItemSizes(true);
    m_preview = new SchemePreview(palette, this);
    m_schemeLabel = new QLabel(this);
    m_schemeLabel->setTextFormat(Qt::PlainText);
    m_schemeLabel->setWordWrap(true);
    auto *previewColumn = new QVBoxLayout();
    previewColumn->setContentsMargins(0, 0, 0, 0);
    previewColumn->setSpacing(4);
    previewColumn->addWidget(m_schemeLabel);
    previewColumn->addWidget(m_preview, 1);
    body->addWidget(m_list, 3);
    body->addLayout(previewColumn, 4);
    layout->addLayout(body, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok |
                                             QDialogButtonBox::Cancel,
                                         this);
    layout->addWidget(buttons);

    for (const TerminalScheme &scheme : terminalSchemes()) {
        auto *item = new QListWidgetItem(scheme.name, m_list);
        if (!scheme.author.isEmpty()) {
            item->setToolTip(scheme.author);
        }
        if (scheme.name == current) {
            m_list->setCurrentItem(item);
        }
    }
    if (m_list->currentItem() == nullptr && m_list->count() > 0) {
        m_list->setCurrentRow(0);
    }

    connect(m_filter, &QLineEdit::textChanged, this,
            &TerminalSchemeDialog::applyFilter);
    connect(m_list, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem *, QListWidgetItem *) { updatePreview(); });
    connect(m_list, &QListWidget::itemActivated, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    updatePreview();
    m_filter->setFocus();
}

QString TerminalSchemeDialog::selectedScheme() const {
    const QListWidgetItem *item = m_list->currentItem();
    return item != nullptr ? item->text() : QString();
}

void TerminalSchemeDialog::applyFilter(const QString &text) {
    const QString needle = text.trimmed();
    QListWidgetItem *firstVisible = nullptr;
    for (int i = 0; i < m_list->count(); ++i) {
        QListWidgetItem *item = m_list->item(i);
        const bool visible =
            needle.isEmpty() ||
            item->text().contains(needle, Qt::CaseInsensitive);
        item->setHidden(!visible);
        if (visible && firstVisible == nullptr) {
            firstVisible = item;
        }
    }
    if (m_list->currentItem() == nullptr ||
        m_list->currentItem()->isHidden()) {
        m_list->setCurrentItem(firstVisible);
    }
}

void TerminalSchemeDialog::updatePreview() {
    const TerminalScheme *scheme = findTerminalScheme(selectedScheme());
    m_preview->setScheme(scheme);
    if (scheme == nullptr) {
        m_schemeLabel->clear();
    } else if (scheme->author.isEmpty()) {
        m_schemeLabel->setText(scheme->name);
    } else {
        m_schemeLabel->setText(
            QStringLiteral("%1 — %2").arg(scheme->name, scheme->author));
        m_schemeLabel->setText(QStringLiteral("%1 — %2").arg(scheme->name, scheme->author));
    }
    m_schemeLabel->setStyleSheet(
        QStringLiteral("color: %1; font-size: 11px;").arg(m_palette.overlay0));
    m_schemeLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 11px;").arg(m_palette.overlay0));
}
