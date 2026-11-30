import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

// Eval code runs in this module's scope and reaches the shell through Main
// eslint-disable-next-line no-unused-vars
import * as Main from './main.js';

import {loadInterfaceXML} from '../misc/fileUtils.js';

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
