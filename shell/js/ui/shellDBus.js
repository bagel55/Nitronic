import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

import * as Config from '../misc/config.js';
import * as ExtensionDownloader from './extensionDownloader.js';
import * as ExtensionUtils from '../misc/extensionUtils.js';
import * as Main from './main.js';

import {loadInterfaceXML} from '../misc/fileUtils.js';

const GnomeShellExtensionsIface = loadInterfaceXML('org.gnome.Shell.Extensions');
const ScreenTimeIface = loadInterfaceXML('io.github.bagel55.Nitronic.Shell.ScreenTime');

/**
 * Runs code for the shell's D-Bus Eval method (unsafe mode only) and answers
 * with whether it succeeded and the JSON of the result or the error
 *
 * @param {string} code - the code to run
 * @param {Gio.DBusMethodInvocation} invocation - the call to answer
 */
export async function evalForDBus(code, invocation) {
    let returnValue;
    let success;
    try {
        returnValue = JSON.stringify(await eval(code));
        // D-Bus has no null or undefined
        if (returnValue === undefined)
            returnValue = '';
        success = true;
    } catch (e) {
        returnValue = `${e}`;
        success = false;
    }
    invocation.return_value(new GLib.Variant('(bs)', [success, returnValue]));
}

export class GnomeShellExtensions {
    constructor() {
        this._dbusImpl = Gio.DBusExportedObject.wrapJSObject(GnomeShellExtensionsIface, this);
        this._dbusImpl.export(Gio.DBus.session, '/org/gnome/Shell');

        this._userExtensionsEnabled = this.UserExtensionsEnabled;
        global.settings.connect('changed::disable-user-extensions', () => {
            if (this._userExtensionsEnabled === this.UserExtensionsEnabled)
                return;

            this._userExtensionsEnabled = this.UserExtensionsEnabled;
            this._dbusImpl.emit_property_changed('UserExtensionsEnabled',
                new GLib.Variant('b', this._userExtensionsEnabled));
        });

        Main.extensionManager.connect('extension-state-changed',
            this._extensionStateChanged.bind(this));
    }

    ListExtensions() {
        const out = {};
        Main.extensionManager.getUuids().forEach(uuid => {
            const dbusObj = this.GetExtensionInfo(uuid);
            out[uuid] = dbusObj;
        });
        return out;
    }

    GetExtensionInfo(uuid) {
        const extension = Main.extensionManager.lookup(uuid) || {};
        return ExtensionUtils.serializeExtension(extension);
    }

    GetExtensionErrors(uuid) {
        const extension = Main.extensionManager.lookup(uuid);
        if (!extension)
            return [];

        if (!extension.errors)
            return [];

        return extension.errors;
    }

    InstallRemoteExtensionAsync([uuid], invocation) {
        return ExtensionDownloader.installExtension(uuid, invocation);
    }

    UninstallExtension(uuid) {
        return ExtensionDownloader.uninstallExtension(uuid);
    }

    EnableExtension(uuid) {
        return Main.extensionManager.enableExtension(uuid);
    }

    DisableExtension(uuid) {
        return Main.extensionManager.disableExtension(uuid);
    }

    LaunchExtensionPrefs(uuid) {
        this.OpenExtensionPrefs(uuid, '', {});
    }

    OpenExtensionPrefs(uuid, parentWindow, options) {
        Main.extensionManager.openExtensionPrefs(uuid, parentWindow, options);
    }

    ReloadExtensionAsync(params, invocation) {
        invocation.return_error_literal(
            Gio.DBusError,
            Gio.DBusError.NOT_SUPPORTED,
            'ReloadExtension is deprecated and does not work');
    }

    CheckForUpdates() {
        ExtensionDownloader.checkForUpdates();
    }

    get ShellVersion() {
        return Config.PACKAGE_VERSION;
    }

    get UserExtensionsEnabled() {
        return !global.settings.get_boolean('disable-user-extensions');
    }

    set UserExtensionsEnabled(enable) {
        global.settings.set_boolean('disable-user-extensions', !enable);
    }

    _extensionStateChanged(_, newState) {
        const state = ExtensionUtils.serializeExtension(newState);
        this._dbusImpl.emit_signal('ExtensionStateChanged',
            new GLib.Variant('(sa{sv})', [newState.uuid, state]));

        this._dbusImpl.emit_signal('ExtensionStatusChanged',
            new GLib.Variant('(sis)', [newState.uuid, newState.state, newState.error]));
    }
}

export class ScreenTimeDBus {
    constructor(breakManager) {
        this._manager = breakManager;

        this._manager.connect('notify::state', this._onNotify.bind(this));
        this._manager.connect('notify::last-break-end-time', this._onNotify.bind(this));

        this._dbusImpl = Gio.DBusExportedObject.wrapJSObject(ScreenTimeIface, this);
        this._dbusImpl.export(Gio.DBus.session, '/io/github/bagel55/Nitronic/Shell/ScreenTime');
    }

    _onNotify() {
        // We always want to notify the two properties together, as clients need
        // both values to be useful. GJS will combine the two emissions for us.
        this._dbusImpl.emit_property_changed('State', new GLib.Variant('u', this.State));
        this._dbusImpl.emit_property_changed('LastBreakEndTime', new GLib.Variant('t', this.LastBreakEndTime));
    }

    get State() {
        return this._manager.state;
    }

    get LastBreakEndTime() {
        return this._manager.lastBreakEndTime;
    }
}
