#pragma once

#include <QDialog>
#include <QString>
#include <functional>
#include <vector>

#include "radio/MessagingCentre.h"
#include "HostNotifications.h"

class QTimer;
class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;
class QTextEdit;

class MessagingWindow final : public QDialog {
public:
    struct Recipient {
        QString id, name, number;
        frondRadio::MessagingCapabilities capabilities;
    };
    struct FaxMachine {
        QString name, folder;
    };
    MessagingWindow(std::shared_ptr<frondRadio::MessagingCentre> store, std::vector<Recipient> recipients,
                    const QString& selected, std::function<std::vector<FaxMachine>()> faxMachines,
                    bool showFaxes, QWidget* parent);

private:
    void pick();
    void send();
    void refresh();
    void selectionChanged();
    void openAttachment();
    void editMessage(bool discard);
    void refreshFaxes();
    QString selectedFax();
    void openFax();
    void saveFax();
    QString nameFor(std::string_view number) const;

    std::shared_ptr<frondRadio::MessagingCentre> store;
    std::vector<Recipient> recipients;
    std::function<std::vector<FaxMachine>()> faxMachines;
    std::vector<frondRadio::MessagingCentre::Message> shown;
    QByteArray picture;
    QComboBox* to = nullptr;
    frondNotifications::Incoming incoming;
    QLabel* cue = nullptr;
    QTimer* clearCue = nullptr;
    QLabel* error = nullptr;
    QListWidget* list = nullptr;
    QListWidget* faxList = nullptr;
    QLabel *faxEmpty = nullptr, *faxError = nullptr;
    QPushButton *faxOpen = nullptr, *faxSave = nullptr;
    QTextEdit* text = nullptr;
    QPushButton *attach = nullptr, *remove = nullptr, *sendButton = nullptr,
                *open = nullptr, *retry = nullptr, *discard = nullptr;
};
