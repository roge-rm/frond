#include "ZaurusPcLinkDialog.h"
#include "CardFiles.h"
#include "DesktopClient.h"
#include "device_type5.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QStyle>
#include <QVBoxLayout>
#include <algorithm>

namespace {
bool isFileName(const QString& name) {
    return !name.isEmpty() && name != "." && name != ".." && !name.contains('/') &&
           !name.contains('\\') && !name.contains(QChar::Null);
}

QString hexPath(const QString& path) {
    return QString::fromLatin1(path.toUtf8().toHex());
}

QString transferArgument(const QString& remote, const QString& local) {
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"remote", remote}, {"local", local}})
                                 .toJson(QJsonDocument::Compact));
}
}

ZaurusPcLinkDialog::ZaurusPcLinkDialog(DesktopClient& client, QWidget* parent)
    : QDialog(parent), client(client) {
    setWindowTitle(tr("PC Link"));
    setObjectName("zaurusPcLinkDialog");
    resize(460, 380);

    auto* layout = new QVBoxLayout(this);
    path = new QLabel(this);
    path->setTextFormat(Qt::PlainText);
    path->setWordWrap(true);
    auto* navigation = new QHBoxLayout;
    up = new QPushButton(tr("Up"), this);
    up->setObjectName("pcLinkUp");
    refresh = new QPushButton(this);
    refresh->setObjectName("pcLinkRefresh");
    navigation->addWidget(path, 1);
    navigation->addWidget(up);
    navigation->addWidget(refresh);
    layout->addLayout(navigation);

    entries = new QListWidget(this);
    entries->setAccessibleName(tr("Zaurus files"));
    entries->setObjectName("pcLinkFiles");
    layout->addWidget(entries, 1);
    status = new QLabel(this);
    status->setObjectName("pcLinkStatus");
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(status);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    send = buttons->addButton(tr("Send file…"), QDialogButtonBox::ActionRole);
    send->setObjectName("pcLinkSend");
    receive = buttons->addButton(tr("Save file…"), QDialogButtonBox::ActionRole);
    receive->setObjectName("pcLinkReceive");
    mkdir = buttons->addButton(tr("New folder…"), QDialogButtonBox::ActionRole);
    mkdir->setObjectName("pcLinkNewFolder");
    remove = buttons->addButton(tr("Delete…"), QDialogButtonBox::ActionRole);
    remove->setObjectName("pcLinkDelete");
    connect(mkdir, &QPushButton::clicked, this, &ZaurusPcLinkDialog::makeFolder);
    connect(remove, &QPushButton::clicked, this, &ZaurusPcLinkDialog::removeEntry);
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(send, &QPushButton::clicked, this, &ZaurusPcLinkDialog::sendFile);
    connect(receive, &QPushButton::clicked, this, &ZaurusPcLinkDialog::receiveFile);
    connect(up, &QPushButton::clicked, this, [this] {
        const auto slash = folder.lastIndexOf('/');
        list(slash < 0 ? QString() : folder.left(slash));
    });
    connect(refresh, &QPushButton::clicked, this, [this] {
        if (connection == Connection::disconnected) connectCable();
        else list(folder);
    });
    connect(entries, &QListWidget::itemActivated, this, [this](QListWidgetItem* row) {
        if (row->data(Qt::UserRole).toBool()) list(pathFor(row->data(Qt::UserRole + 1).toString()));
    });
    connect(entries, &QListWidget::currentItemChanged, this, &ZaurusPcLinkDialog::updateButtons);
    timer.setInterval(200);
    connect(&timer, &QTimer::timeout, this, &ZaurusPcLinkDialog::pump);
    updateButtons();
}

void ZaurusPcLinkDialog::browse(int device, const QString& profileFiles) {
    if (connection != Connection::disconnected) return;
    linda = deviceTypeIsLinda5(device);
    standalone = linda || device == deviceTypeCasioBe300;
    nokia = deviceTypeIsNokiaS80v25(device);
    if (nokia && profileFiles.isEmpty()) return;
    phoneFiles = standalone ? QString() : profileFiles;
    setWindowTitle(standalone ? tr("Files") : phoneFiles.isEmpty() ? tr("PC Link") : tr("Phone files"));
    entries->setAccessibleName(standalone ? tr("Files") : phoneFiles.isEmpty() ? tr("Zaurus files") : tr("Phone files"));
    status->clear();
    folder.clear();
    haveListing = removable = false;
    entries->clear();
    open();
    connectCable();
}

void ZaurusPcLinkDialog::connectCable() {
    if (standalone) {
        connection = Connection::ready;
        list({});
        updateButtons();
        return;
    }
    if (phoneFiles.isEmpty() ? client.request("zaurus-pc-link-open")
                             : client.request("pc-link-mode", "cable-if-off")) {
        connection = Connection::opening;
        attaching = !phoneFiles.isEmpty();
        status->setText(tr("Connecting…"));
    } else {
        status->setText(tr("The emulator is busy. Try again."));
    }
    updateButtons();
}

void ZaurusPcLinkDialog::done(int result) {
    if (connection == Connection::opening || connection == Connection::ready) {
        if (usesPcFiles() && job != Job::none) client.cancelFiles();
        job = Job::none;
        closeCable();
    }
    QDialog::done(result);
}

void ZaurusPcLinkDialog::closeCable() {
    if (!standalone && !phoneFiles.isEmpty() && !attaching && !ownsCable) {
        connection = Connection::disconnected;
        timer.stop();
        updateButtons();
        return;
    }
    connection = Connection::closing;
    timer.start();
    pump();
}

void ZaurusPcLinkDialog::machineStopped() {
    timer.stop();
    connection = Connection::disconnected;
    job = Job::none;
    attaching = ownsCable = false;
    reject();
}

void ZaurusPcLinkDialog::pump() {
    if (attaching) return;
    if (connection == Connection::closing) {
        if (standalone ? client.request("pc-files-close") : phoneFiles.isEmpty() ? client.request("zaurus-pc-link-close") : client.request("pc-link-mode", "off")) timer.stop();
    } else if (!phoneFiles.isEmpty() && connection == Connection::opening) {
        if (phoneWait.hasExpired(60000)) {
            status->setText(nokia ? tr("The USB connection timed out.") : tr("Connect the phone in PC connect mode."));
            closeCable();
            return;
        }
        client.request("pc-link-state");
    } else if (!usesPcFiles() && job != Job::none) {
        client.request("zaurus-pc-link-result");
    }
}

void ZaurusPcLinkDialog::start(Job next, const QString& command, const QString& argument, const QString& text) {
    if (!isVisible() || connection != Connection::ready || job != Job::none) return;
    if (!client.request(command, argument)) {
        status->setText(tr("The emulator is busy. Try again."));
        return;
    }
    job = next;
    status->setText(text);
    updateButtons();
}

void ZaurusPcLinkDialog::list(const QString& nextFolder) {
    if (job != Job::none) return;
    requestedFolder = nextFolder;
    if (!usesPcFiles()) start(Job::list, "zaurus-pc-link-list", nextFolder, tr("Reading files…"));
    else start(Job::list, "pc-files-list", hexPath(nextFolder.endsWith(':') ? nextFolder + '/' : nextFolder),
               tr("Reading files…"));
}

QString ZaurusPcLinkDialog::pathFor(const QString& name) const {
    return folder.isEmpty() ? name : folder + '/' + name;
}

QString ZaurusPcLinkDialog::cardName(const QString& name) const {
    if (name == "Main_Memory") return tr("Main Memory");
    if (name == "SD_Card") return tr("SD card");
    if (name == "CF_Card") return tr("CF card");
    return name;
}

void ZaurusPcLinkDialog::sendFile() {
    if ((standalone || removable || !phoneFiles.isEmpty()) && folder.isEmpty()) return;
    const auto file = QFileDialog::getOpenFileName(this, tr("Send a file"), phoneFiles);
    if (file.isEmpty()) return;
    const QFileInfo info(file);
    const auto remote = pathFor(info.fileName());
    if (!usesPcFiles()) start(Job::send, "zaurus-pc-link-send",
                                   transferArgument(remote, info.absoluteFilePath()), tr("Sending file…"));
    else {
        uploadName = info.fileName();
        uploadPath = info.absoluteFilePath();
        sendPhoneFile();
    }
}

void ZaurusPcLinkDialog::sendPhoneFile(bool replace) {
    if (linda && replace) return;
    start(Job::send, replace ? "pc-files-put-replace" : "pc-files-put",
          hexPath(pathFor(uploadName)) + '\n' + hexPath(uploadPath), tr("Sending file…"));
}

void ZaurusPcLinkDialog::askAboutUpload() {
    QMessageBox box(QMessageBox::Question, tr("Name in use"), tr("%1 is already here.").arg(uploadName),
                    QMessageBox::NoButton, this);
    auto* replace = box.addButton(tr("Replace"), QMessageBox::AcceptRole);
    auto* both = box.addButton(tr("Keep both"), QMessageBox::AcceptRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(both);
    box.exec();
    if (box.clickedButton() == replace) {
        sendPhoneFile(true);
    } else if (box.clickedButton() == both) {
        uploadName = frondCardFiles::keepBothName(uploadName, [this](const QString& candidate) {
            for (int row = 0; row < entries->count(); ++row)
                if (entries->item(row)->data(Qt::UserRole + 1).toString().compare(candidate, Qt::CaseInsensitive) == 0)
                    return true;
            return false;
        });
        sendPhoneFile();
    } else {
        status->clear();
    }
}

void ZaurusPcLinkDialog::receiveFile() {
    const auto* row = entries->currentItem();
    if (!row || row->data(Qt::UserRole).toBool()) return;
    const auto name = row->data(Qt::UserRole + 1).toString();
    const auto remote = pathFor(name);
    const auto defaultPath = QDir(phoneFiles.isEmpty() ? QDir::homePath() : phoneFiles).filePath(name);
    const auto file = QFileDialog::getSaveFileName(this, tr("Save a file"), defaultPath);
    if (file.isEmpty()) return;
    if (!usesPcFiles()) start(Job::receive, "zaurus-pc-link-receive",
                                   transferArgument(remote, QFileInfo(file).absoluteFilePath()), tr("Receiving file…"));
    else start(Job::receive, "pc-files-get", hexPath(remote) + '\n' + hexPath(QFileInfo(file).absoluteFilePath()),
               tr("Receiving file…"));
}

void ZaurusPcLinkDialog::makeFolder() {
    if (standalone) return;
    const auto name = QInputDialog::getText(this, tr("New folder"), tr("Name"));
    if (name.isEmpty()) return;
    if (!isFileName(name)) { status->setText(tr("Enter a folder name.")); return; }
    start(Job::change, "pc-files-mkdir", hexPath(pathFor(name)), tr("Making folder…"));
}

void ZaurusPcLinkDialog::removeEntry() {
    const auto* row = entries->currentItem();
    // Nokia USB deletes the whole folder, including any files the phone hid.
    if (!row || folder.isEmpty() || ((standalone || nokia) && row->data(Qt::UserRole).toBool())) return;
    const auto name = row->data(Qt::UserRole + 1).toString();
    const auto remote = pathFor(name) + (row->data(Qt::UserRole).toBool() ? "/" : "");
    if (QMessageBox::question(this, tr("Delete"), tr("Delete %1?").arg(name)) == QMessageBox::Yes)
        start(Job::change, "pc-files-delete", hexPath(remote), tr("Deleting…"));
}

void ZaurusPcLinkDialog::showListing(const QString& listing) {
    struct Entry { QString name; bool directory; };
    QList<Entry> files;
    if (!usesPcFiles()) {
        const auto document = QJsonDocument::fromJson(listing.toUtf8());
        if (!document.isArray()) {
            status->setText(tr("Couldn't read the folder listing."));
            return;
        }
        for (const auto& value : document.array()) {
            const auto row = value.toObject();
            const auto name = row.value("name").toString();
            if (isFileName(name) && row.value("directory").isBool())
                files.append({name, row.value("directory").toBool()});
        }
    } else {
        for (const auto& line : listing.split('\n', Qt::SkipEmptyParts)) {
            const auto fields = line.split('\t');
            if (fields.size() != 3 || (fields[0] != "d" && fields[0] != "f")) continue;
            const auto name = QString::fromUtf8(QByteArray::fromHex(fields[2].toLatin1()));
            if (linda && requestedFolder.isEmpty() && (name != "C:" || fields[0] != "d")) continue;
            if (isFileName(name)) files.append({name, fields[0] == "d"});
        }
    }
    std::sort(files.begin(), files.end(), [](const Entry& a, const Entry& b) {
        return a.directory != b.directory ? a.directory : a.name.localeAwareCompare(b.name) < 0;
    });
    entries->clear();
    const bool choosingCard = removable && requestedFolder.isEmpty();
    for (const auto& file : files) {
        auto* row = new QListWidgetItem(style()->standardIcon(file.directory ? QStyle::SP_DirIcon : QStyle::SP_FileIcon),
                                        choosingCard ? cardName(file.name) : file.name, entries);
        row->setData(Qt::UserRole, file.directory);
        row->setData(Qt::UserRole + 1, file.name);
    }
    folder = requestedFolder;
    haveListing = true;
    status->setText(files.isEmpty() ? (choosingCard ? tr("No storage volumes are available.") : tr("No files"))
                                    : QString());
}

void ZaurusPcLinkDialog::reply(const QString& command, bool ok, const QString& code, const QString& message) {
    if ((command == "pc-link-mode" || command == "pc-link-state") && !phoneFiles.isEmpty()) {
        if (command == "pc-link-mode" && attaching) {
            attaching = false;
            ownsCable = ok && code == "attached";
            phoneWait.start();
            if (connection == Connection::closing) {
                closeCable();
                return;
            }
        }
        if (connection == Connection::closing) {
            if (message == "off" || !ok) {
                ownsCable = false;
                connection = Connection::disconnected;
                timer.stop();
                updateButtons();
            } else pump();
        } else if (connection == Connection::opening) {
            if (ok && message == "waiting") {
                status->setText(nokia ? tr("Waiting for USB…") : tr("Waiting for PC connect mode…"));
                if (!timer.isActive()) timer.start();
            } else {
                timer.stop();
                connection = ok && message == "connected" ? Connection::ready : Connection::disconnected;
                if (connection == Connection::ready) list({});
                else {
                    status->setText(ok ? tr("Phone disconnected.") : message);
                    if (ok && message == "off") ownsCable = false;
                    if (ownsCable) closeCable();
                }
                updateButtons();
            }
        }
        return;
    }
    if (command == "zaurus-pc-link-close" || command == "pc-files-close") {
        connection = Connection::disconnected;
        timer.stop();
        return;
    }
    if (connection == Connection::closing) {
        if (command == "zaurus-pc-link-open" && !ok) {
            connection = Connection::disconnected;
            timer.stop();
        } else pump();
        return;
    }
    if (command == "zaurus-pc-link-open") {
        connection = ok ? Connection::ready : Connection::disconnected;
        if (ok) {
            removable = message == "removable";
            list({});
        } else status->setText(message);
        updateButtons();
        return;
    }
    if (job == Job::none) return;
    if (ok && (code == "started" || code == "busy")) {
        if (!timer.isActive()) timer.start();
        return;
    }
    const auto completed = job;
    job = Job::none;
    timer.stop();
    if (!ok && completed == Job::send && code == "exists" && usesPcFiles() && !linda) {
        QTimer::singleShot(0, this, [this] {
            if (isVisible() && connection == Connection::ready && job == Job::none) askAboutUpload();
        });
    }
    else if (!ok) status->setText(message);
    else if (!usesPcFiles() && code != "done") status->setText(tr("Couldn't read the transfer result."));
    else if (completed == Job::list) showListing(message);
    else if ((completed == Job::send || completed == Job::change)) list(folder);
    else status->setText(tr("File saved."));
    updateButtons();
}

void ZaurusPcLinkDialog::updateButtons() {
    if (usesPcFiles()) path->setText(folder.isEmpty() ? tr("Drives") : folder);
    else if (!removable) path->setText(folder.isEmpty() ? tr("Internal Disk") : tr("Internal Disk / %1").arg(folder));
    else if (folder.isEmpty()) path->setText(tr("Storage"));
    else {
        const auto slash = folder.indexOf('/');
        path->setText(slash < 0 ? cardName(folder)
                               : tr("%1 / %2").arg(cardName(folder.left(slash)), folder.mid(slash + 1)));
    }
    const bool idle = connection == Connection::ready && job == Job::none;
    refresh->setText(connection == Connection::disconnected ? tr("Connect") : tr("Refresh"));
    refresh->setEnabled(idle || connection == Connection::disconnected);
    up->setEnabled(idle && !folder.isEmpty());
    entries->setEnabled(idle && haveListing);
    send->setEnabled(idle && haveListing && ((!removable && !usesPcFiles()) ||
                                        (!folder.isEmpty() && (phoneFiles.isEmpty() || !folder.startsWith("Z:")))));
    const auto* row = entries->currentItem();
    mkdir->setVisible(!phoneFiles.isEmpty());
    remove->setVisible(usesPcFiles());
    mkdir->setEnabled(idle && haveListing && !folder.isEmpty() && !folder.startsWith("Z:"));
    remove->setEnabled(idle && !folder.isEmpty() && !folder.startsWith("Z:") && row &&
                       ((!standalone && !nokia) || !row->data(Qt::UserRole).toBool()));
    receive->setEnabled(idle && row && !row->data(Qt::UserRole).toBool());
}
