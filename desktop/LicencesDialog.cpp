#include "LicencesDialog.h"

#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QPlainTextEdit>
#include <QVBoxLayout>

static QString fileText(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

// The texts built in are the ones for Frond's own code. Those of the libraries in the Windows and Mac packages
// are only in the package's licences folder.
static QString licenceText(const QString& name) {
    const QString builtIn = fileText(":/licences/" + name);
    if (!builtIn.isEmpty()) return builtIn;
#ifdef Q_OS_MACOS
    return fileText(QCoreApplication::applicationDirPath() + "/../Resources/licences/" + name);
#else
    return fileText(QCoreApplication::applicationDirPath() + "/licences/" + name);
#endif
}

static QString heading(const QString& title) {
    const QString line(72, '=');
    return "\n\n" + line + "\n" + title + "\n" + line + "\n";
}

QString thirdPartyNotices() {
    Q_INIT_RESOURCE(licences);
    QString text = QObject::tr("Frond is free software under the GNU General Public License, version 3 or later, "
                               "with no warranty. The full text is in the LICENSE file. ");
    QStringList bundled;
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
#ifdef Q_OS_WIN
    const QChar package = 'w';
#else
    const QChar package = 'm';
#endif
    text += QObject::tr("Qt, SDL, libslirp and the other libraries that come with it are listed below too.");
#else
    const QChar package = 'd';
    // The AppImage has its libraries' notices here. The Debian package uses the system's libraries.
    const QDir notices(QCoreApplication::applicationDirPath() + "/../share/doc/bundled");
    bundled = notices.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    text += bundled.isEmpty() ? QObject::tr("Qt, SDL, libslirp and the other shared libraries are the system's, with their own licences.")
                              : QObject::tr("Qt, SDL, libslirp and the other libraries that come with it are listed at the end.");
#endif
    text += QObject::tr("\n\nThe source code of the libraries that come with Frond is in Frond-%1-library-sources.tar at "
                        "https://github.com/roge-rm/frond/releases").arg(QCoreApplication::applicationVersion());
    text += QObject::tr("\n\nFrond also contains:\n");
    for (const QString& line : fileText(":/licences/index.tsv").split('\n', Qt::SkipEmptyParts)) {
        const QStringList fields = line.split('\t');
        if (fields.size() < 4 || (!fields[3].contains('d') && !fields[3].contains(package))) continue;
        text += heading(fields[1] + " (" + fields[2] + ")");
        for (const QString& file : fields[0].split(',')) text += "\n" + licenceText(file).trimmed() + "\n";
    }
#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
    for (const QString& name : bundled)
        text += heading(name) + "\n" + fileText(notices.filePath(name + "/copyright")).trimmed() + "\n";
#endif
    return text;
}

void showLicences(QWidget* parent) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("Licences"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* view = new QPlainTextEdit(&dialog);
    view->setObjectName("licencesText");
    view->setReadOnly(true);
    view->setLineWrapMode(QPlainTextEdit::NoWrap);
    view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    view->setPlainText(thirdPartyNotices());
    layout->addWidget(view);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(720, 520);
    dialog.exec();
}
