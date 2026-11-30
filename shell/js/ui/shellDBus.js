import GLib from 'gi://GLib';

// Eval code runs in this module's scope and reaches the shell through Main
// eslint-disable-next-line no-unused-vars
import * as Main from './main.js';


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
