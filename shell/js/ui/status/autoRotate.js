import Gio from 'gi://Gio';
import GObject from 'gi://GObject';
import Shell from 'gi://Shell';

import * as SystemActions from '../../misc/systemActions.js';


const RotationToggle = GObject.registerClass(
class RotationToggle extends Shell.QuickToggle {
    _init() {
        this._systemActions = new SystemActions.getDefault();

        super._init({
            title: _('Auto Rotate'),
        });

        this._systemActions.bind_property('can-lock-orientation',
            this, 'visible',
            GObject.BindingFlags.DEFAULT |
            GObject.BindingFlags.SYNC_CREATE);
        this._systemActions.bind_property('orientation-lock-icon',
            this, 'icon-name',
            GObject.BindingFlags.DEFAULT |
            GObject.BindingFlags.SYNC_CREATE);

        this._settings = new Gio.Settings({
            schema_id: 'io.github.bagel55.Nitronic.Daemon.peripherals.touchscreen',
        });
        this._settings.bind('orientation-lock',
            this, 'checked',
            Gio.SettingsBindFlags.INVERT_BOOLEAN);

        this.connect('clicked',
            () => this._systemActions.activateLockOrientation());
    }
});

export const Indicator = GObject.registerClass(
class Indicator extends Shell.SystemIndicator {
    _init() {
        super._init();

        this.add_quick_settings_item(new RotationToggle());
    }
});
