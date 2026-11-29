import GObject from 'gi://GObject';
import Shell from 'gi://Shell';

import * as Main from '../main.js';

const AuthenticationAgent = GObject.registerClass(
class AuthenticationAgent extends Shell.PolkitAuthenticationAgent {
    _init() {
        super._init();

        this._currentDialog = null;
        this.connect('initiate', this._onInitiate.bind(this));
        this.connect('cancel', this._onCancel.bind(this));
        this._sessionUpdatedId = 0;
    }

    enable() {
        try {
            this.register();
        } catch {
            log('Failed to register AuthenticationAgent');
        }
    }

    disable() {
        try {
            this.unregister();
        } catch {
            log('Failed to unregister AuthenticationAgent');
        }
    }

    _onInitiate(nativeAgent, actionId, message, iconName, cookie, userNames) {
        // Don't pop up a dialog while locked, unless it's triggered by user
        // action from the lock screen, such as extending the session limits
        if (Main.sessionMode.is_locked &&
            actionId !== 'org.freedesktop.Malcontent.SessionLimits.Extend') {
            Main.sessionMode.connectObject('updated', () => {
                Main.sessionMode.disconnectObject(this);

                this._onInitiate(nativeAgent, actionId, message, iconName, cookie, userNames);
            }, this);
            return;
        }

        const dialog = Shell.PolkitDialog.new(actionId, message, cookie, userNames);
        Main.sessionMode.connectObject('updated',
            () => (dialog.visible = !Main.sessionMode.is_locked), dialog);
        dialog.connect('done', this._onDialogDone.bind(this));
        this._currentDialog = dialog;
    }

    _onCancel(_nativeAgent) {
        this._completeRequest(false);
    }

    _onDialogDone(_dialog, dismissed) {
        this._completeRequest(dismissed);
    }

    _completeRequest(dismissed) {
        this._currentDialog.dismiss();
        this._currentDialog = null;

        Main.sessionMode.disconnectObject(this);

        this.complete(dismissed);
    }
});

export {AuthenticationAgent as Component};
