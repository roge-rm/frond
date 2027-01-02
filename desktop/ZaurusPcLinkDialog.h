#pragma once

#include <QDialog>
#include <QElapsedTimer>
#include <QTimer>

class DesktopClient;
class QLabel;
class QListWidget;
class QPushButton;

class ZaurusPcLinkDialog : public QDialog {
    Q_OBJECT
 public:
    ZaurusPcLinkDialog(DesktopClient& client, QWidget* parent);
    void browse(int device, const QString& profileFiles = {});
    void machineStopped();
    void pump();
    void reply(const QString& command, bool ok, const QString& code, const QString& message);
 protected:
    void done(int result) override;
 private:
    enum class Connection { disconnected, opening, ready, closing };
    enum class Job { none, list, send, receive, change };
    void connectCable();
    void closeCable();
    void list(const QString& folder);
    void sendFile();
    void sendPhoneFile(bool replace = false);
    void askAboutUpload();
    void receiveFile();
    void makeFolder();
    void removeEntry();
    void start(Job job, const QString& command, const QString& argument, const QString& status);
    void showListing(const QString& listing);
    void updateButtons();
    QString pathFor(const QString& name) const;
    QString cardName(const QString& name) const;

    DesktopClient& client;
    QTimer timer;
    QElapsedTimer phoneWait;
    Connection connection{Connection::disconnected};
    Job job{Job::none};
    bool haveListing{false}, removable{false};
    bool attaching{false}, ownsCable{false};
    bool standalone{}, nokia{}, linda{};
    bool usesPcFiles() const { return standalone || !phoneFiles.isEmpty(); }
    QString folder, requestedFolder, phoneFiles;
    QString uploadName, uploadPath;
    QLabel *path, *status;
    QListWidget* entries;
    QPushButton *up, *refresh, *send, *receive, *mkdir, *remove;
};
