import Gio from 'gi://Gio';
import Shell from 'gi://Shell';

import * as MessageTray from './messageTray.js';
import * as Params from '../misc/params.js';

// The dialogs and the org.gtk.MountOperationHandler service are C
// (Shell.MountQuestionDialog, Shell.MountPasswordDialog,
// Shell.ProcessesDialog, Shell.MountOperationHandler); this wires a
// mount operation to them and shows unmount progress as a notification.

export class ShellMountOperation {
    constructor(source, params) {
        params = Params.parse(params, {existingDialog: null});

        this._dialog = null;
        this._existingDialog = params.existingDialog;
        this._processesDialog = null;

        this.mountOp = new Shell.MountOperation();

        this.mountOp.connect('ask-question',
            this._onAskQuestion.bind(this));
        this.mountOp.connect('ask-password',
            this._onAskPassword.bind(this));
        this.mountOp.connect('show-processes-2',
            this._onShowProcesses2.bind(this));
        this.mountOp.connect('aborted',
            this.close.bind(this));
        this.mountOp.connect('show-unmount-progress',
            this._onShowUnmountProgress.bind(this));

        this._drive = source.get_drive();
        this._drive?.connectObject('disconnected',
            this.close.bind(this), this);
    }

    _closeExistingDialog() {
        if (!this._existingDialog)
            return;

        this._existingDialog.close();
        this._existingDialog = null;
    }

    _onAskQuestion(op, message, choices) {
        this._closeExistingDialog();
        this._dialog = Shell.MountQuestionDialog.new();

        this._dialog.connectObject('response',
            (object, choice) => {
                this.mountOp.set_choice(choice);
                this.mountOp.reply(Gio.MountOperationResult.HANDLED);

                this.close();
            }, this);

        this._dialog.update(message, choices);
        this._dialog.open();
    }

    _onAskPassword(op, message, defaultUser, defaultDomain, flags) {
        if (this._existingDialog) {
            this._dialog = this._existingDialog;
            this._dialog.reask_password();
        } else {
            this._dialog = Shell.MountPasswordDialog.new(message, flags);
        }

        this._dialog.connectObject('response',
            (object, choice, password, remember, hiddenVolume, systemVolume, pim) => {
                if (choice === -1) {
                    this.mountOp.reply(Gio.MountOperationResult.ABORTED);
                } else {
                    if (remember)
                        this.mountOp.set_password_save(Gio.PasswordSave.PERMANENTLY);
                    else
                        this.mountOp.set_password_save(Gio.PasswordSave.NEVER);

                    this.mountOp.set_password(password);
                    this.mountOp.set_is_tcrypt_hidden_volume(hiddenVolume);
                    this.mountOp.set_is_tcrypt_system_volume(systemVolume);
                    this.mountOp.set_pim(pim);
                    this.mountOp.reply(Gio.MountOperationResult.HANDLED);
                }
            }, this);
        this._dialog.open();
    }

    close(_op) {
        this._closeExistingDialog();
        this._processesDialog = null;

        if (this._dialog) {
            this._dialog.close();
            this._dialog = null;
        }

        this._notification?.destroy(Shell.NotificationDestroyedReason.DISMISSED);
        this._notification = null;

        if (this._drive) {
            this._drive.disconnectObject(this);
            this._drive = null;
        }
    }

    _onShowProcesses2(op) {
        this._closeExistingDialog();

        const processes = op.get_show_processes_pids();
        const choices = op.get_show_processes_choices();
        const message = op.get_show_processes_message();

        if (!this._processesDialog) {
            this._processesDialog = Shell.ProcessesDialog.new();
            this._dialog = this._processesDialog;

            this._processesDialog.connectObject('response',
                (object, choice) => {
                    if (choice === -1) {
                        this.mountOp.reply(Gio.MountOperationResult.ABORTED);
                    } else {
                        this.mountOp.set_choice(choice);
                        this.mountOp.reply(Gio.MountOperationResult.HANDLED);
                    }

                    this.close();
                }, this);
            this._processesDialog.open();
        }

        this._processesDialog.update(message, processes, choices);
    }

    _onShowUnmountProgress(op, message, timeLeft, bytesLeft) {
        if (bytesLeft === 0)
            this._showUnmountNotificationDone(message);
        else
            this._showUnmountNotification(message);
    }

    borrowDialog() {
        this._dialog?.disconnectObject(this);
        return this._dialog;
    }

    _createNotification(title, body) {
        this._notification?.destroy(Shell.NotificationDestroyedReason.DISMISSED);

        const source = MessageTray.getSystemSource();
        this._notification = new Shell.Notification({
            source,
            title,
            body,
            isTransient: true,
            iconName: 'media-removable-symbolic',
        });

        this._notification.connect('destroy', () => delete this._notification);
        source.add_notification(this._notification);
    }

    _showUnmountNotificationDone(message) {
        if (message)
            this._createNotification(message, null);
    }

    _showUnmountNotification(message) {
        const [title, body] = message.split('\n', 2);

        if (!this._notification)
            this._createNotification(title, body);
        else
            this._notification.set({title, body});
    }
}
