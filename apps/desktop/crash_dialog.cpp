#include "crash_dialog.hpp"

#include <QClipboard>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>
#include <utility>

CrashDialog::CrashDialog(QString reportPath, QStringList restartArgs, Palette palette, QWidget *parent)
    : QDialog(parent)
    , m_reportPath(std::move(reportPath))
    , m_restartArgs(std::move(restartArgs))
    , m_palette(std::move(palette)) {
    QFile file(m_reportPath);
    if (file.open(QIODevice::ReadOnly)) {
        m_report = QString::fromUtf8(file.readAll());
    }
    if (m_report.isEmpty()) {
        m_report = QStringLiteral("Nessun report disponibile (%1).").arg(m_reportPath);
    }

    setWindowTitle(QStringLiteral("Scampi si è bloccato"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    setMinimumSize(640, 460);
    resize(780, 580);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 18);
    layout->setSpacing(12);

    auto *header = new QHBoxLayout();
    header->setSpacing(14);
    auto *icon = new QLabel(this);
    icon->setPixmap(themedPixmap(QStringLiteral("alert-triangle"), m_palette.red, 34));
    icon->setFixedSize(38, 38);
    icon->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
    header->addWidget(icon);

    auto *titles = new QVBoxLayout();
    titles->setSpacing(2);
    auto *title = new QLabel(QStringLiteral("Scampi si è bloccato"), this);
    title->setStyleSheet(QStringLiteral("font-size: 18px; font-weight: 600;"));
    auto *subtitle = new QLabel(QStringLiteral("Si è verificato un errore imprevisto. Il report qui sotto "
                                               "può essere copiato e allegato a una segnalazione."),
                                this);
    subtitle->setWordWrap(true);
    subtitle->setStyleSheet(QStringLiteral("color: %1;").arg(m_palette.subtext0));
    titles->addWidget(title);
    titles->addWidget(subtitle);
    header->addLayout(titles, 1);
    layout->addLayout(header);

    auto *summary = new QLabel(summarizeReport(), this);
    summary->setObjectName(QStringLiteral("crashSummary"));
    summary->setWordWrap(true);
    summary->setTextFormat(Qt::PlainText);
    summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    summary->setStyleSheet(QStringLiteral("background-color: %1; border: 1px solid %2; "
                                          "border-radius: 8px; padding: 8px 10px; color: %3;")
                               .arg(m_palette.mantle, m_palette.red, m_palette.red));
    layout->addWidget(summary);

    auto *detailsLabel = new QLabel(QStringLiteral("Dettagli del crash"), this);
    detailsLabel->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;").arg(m_palette.subtext0));
    layout->addWidget(detailsLabel);

    m_details = new QPlainTextEdit(this);
    m_details->setObjectName(QStringLiteral("crashDetails"));
    m_details->setReadOnly(true);
    m_details->setPlainText(m_report);
    m_details->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_details->setStyleSheet(QStringLiteral("QPlainTextEdit { background-color: %1; color: %2; "
                                            "border: 1px solid %3; border-radius: 8px; padding: 8px; "
                                            "font-family: \"JetBrains Mono\", monospace; font-size: 11px; }")
                                 .arg(m_palette.mantle, m_palette.subtext0, m_palette.surface0));
    layout->addWidget(m_details, 1);

    auto *footer = new QHBoxLayout();
    footer->setSpacing(8);
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("crashStatus"));
    m_status->setStyleSheet(QStringLiteral("color: %1;").arg(m_palette.overlay0));
    footer->addWidget(m_status, 1);

    auto *openFolder = new QPushButton(QStringLiteral("Apri cartella"), this);
    openFolder->setObjectName(QStringLiteral("crashOpenFolderButton"));
    footer->addWidget(openFolder);

    m_copyButton = new QPushButton(QStringLiteral("Copia errore"), this);
    m_copyButton->setObjectName(QStringLiteral("crashCopyButton"));
    m_copyButton->setIcon(themedIcon(QStringLiteral("copy"), m_palette.text, 16));
    footer->addWidget(m_copyButton);

    m_restartButton = new QPushButton(QStringLiteral("Riavvia Scampi"), this);
    m_restartButton->setObjectName(QStringLiteral("crashRestartButton"));
    m_restartButton->setIcon(themedIcon(QStringLiteral("refresh"), m_palette.base, 16));
    m_restartButton->setStyleSheet(QStringLiteral("QPushButton { background-color: %1; color: %2; "
                                                  "border: 1px solid %1; border-radius: 6px; "
                                                  "padding: 6px 16px; font-weight: 600; } "
                                                  "QPushButton:hover { background-color: %3; "
                                                  "border-color: %3; }")
                                       .arg(m_palette.blue, m_palette.base, m_palette.lavender));
    footer->addWidget(m_restartButton);

    auto *close = new QPushButton(QStringLiteral("Chiudi"), this);
    close->setObjectName(QStringLiteral("crashCloseButton"));
    footer->addWidget(close);
    layout->addLayout(footer);

    connect(m_copyButton, &QPushButton::clicked, this, &CrashDialog::copyReport);
    connect(m_restartButton, &QPushButton::clicked, this, &CrashDialog::restartApplication);
    connect(openFolder, &QPushButton::clicked, this, &CrashDialog::openReportFolder);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
}

void CrashDialog::copyReport() {
    QGuiApplication::clipboard()->setText(m_report);
    m_status->setText(QStringLiteral("Report copiato negli appunti."));
    m_status->setStyleSheet(QStringLiteral("color: %1;").arg(m_palette.green));
}

void CrashDialog::restartApplication() {
    if (!QProcess::startDetached(QCoreApplication::applicationFilePath(), m_restartArgs, QDir::currentPath())) {
        QMessageBox::warning(this, QStringLiteral("Riavvio"),
                             QStringLiteral("Impossibile riavviare Scampi. Avvialo manualmente."));
        return;
    }
    m_restartRequested = true;
    accept();
}

void CrashDialog::openReportFolder() {
    const QString folder = QFileInfo(m_reportPath).absolutePath();
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(folder))) {
        m_status->setText(QStringLiteral("Cartella: %1").arg(folder));
    }
}

QString CrashDialog::summarizeReport() const {
    QString error;
    QString signal;
    const QStringList lines = m_report.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (line.startsWith(QLatin1String("Error: "))) {
            error = line.mid(7).trimmed();
        } else if (line.startsWith(QLatin1String("Signal: "))) {
            signal = line.mid(8).trimmed();
        }
        if (!error.isEmpty()) {
            break;
        }
    }
    if (!error.isEmpty()) {
        return error;
    }
    if (!signal.isEmpty()) {
        return QStringLiteral("Segnale: %1").arg(signal);
    }
    return QStringLiteral("Errore imprevisto.");
}
