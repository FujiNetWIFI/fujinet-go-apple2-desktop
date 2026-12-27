/*
 * Settings dialog for the KDE/Qt frontend.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLineEdit>
#include <QString>
#include <QVector>

#include "apple2session.h"

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    /* startTab names the tab to open on: "Input"; anything else is Machine. */
    explicit SettingsDialog(apple2session *session, QWidget *parent = nullptr,
                            const QString &startTab = QString());

    /* True when a machine/slot option changed, so the caller knows the
     * session has to be restarted for it to take effect. */
    bool machineDirty() const { return m_machineDirty; }

    /* The Input tab's Open Controllers closed the dialog (as OK): the caller
     * opens the window once the modal dialog is gone. */
    bool openControllers() const { return m_openControllers; }

    /* Saves the external FujiNet fields first; an address that is not
     * host:port keeps the dialog open. */
    void done(int result) override;

signals:
    /* Display-only options apply live. */
    void displayChanged();

private:
    /* A combo over one of the session's core-option label tables, stored by
     * name: these are strings AppleWin matches literally, so storing an index
     * would silently change meaning if the core reordered its values. */
    QComboBox *addOptionRow(class QFormLayout *form, const QString &label,
                            const char *key,
                            const char *(*nameAt)(int), const char *def);

    QWidget *iigsBox();
    /* The IIgs's options for a IIgs, the video mode and slots for the rest. */
    void showMachineRows();

    apple2session *m_session;
    QFormLayout *m_machineForm = nullptr;
    QComboBox *m_video = nullptr;
    QWidget *m_slots = nullptr;
    QWidget *m_iigs = nullptr;
    QCheckBox *m_external = nullptr;
    QLineEdit *m_externalAddr = nullptr;
    bool m_machineDirty = false;
    bool m_openControllers = false;
};
