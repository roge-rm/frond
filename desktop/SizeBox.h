#pragma once

#include "SessionStore.h"

#include <QComboBox>
#include <algorithm>
#include <QSignalBlocker>

// The Size list: Fit, Whole steps, 1x, 1.5x, 2x, 3x. The value is a frondSessions size choice.
class SizeBox : public QComboBox {
public:
    explicit SizeBox(QWidget* parent = nullptr) : QComboBox(parent) {
        addItem(QObject::tr("Fit"), frondSessions::sizeFit);
        addItem(QObject::tr("Whole steps"), frondSessions::sizeWhole);
        for (const int quarters : frondSessions::sizeFixed) addItem(QObject::tr("%1×").arg(quarters / 4.0), quarters);
    }
    int value() const { return currentData().toInt(); }
    // Any saved value goes to its nearest choice.
    void setValue(int size) { setCurrentIndex(std::max(0, findData(frondSessions::sizeChoice(size)))); }
};
