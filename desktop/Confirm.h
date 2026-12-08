#pragma once
#include <QMessageBox>
#include <QPushButton>
#include <QString>

// A question with a verb button instead of Yes, and Cancel as the default. The verb has the destructive role.
inline bool confirmVerb(QWidget* parent, const QString& title, const QString& text, const QString& verb) {
    QMessageBox box(QMessageBox::Question, title, text, QMessageBox::NoButton, parent);
    QAbstractButton* action = box.addButton(verb, QMessageBox::DestructiveRole);
    QAbstractButton* cancel = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(qobject_cast<QPushButton*>(cancel));
    box.setEscapeButton(cancel);
    box.exec();
    return box.clickedButton() == action;
}
