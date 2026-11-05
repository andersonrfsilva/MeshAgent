/*
Copyright 2018-2020 Intel Corporation

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
*/

function _Scan()
{
    if (this._closing || !this.Handle) { return (false); }
    var wlanInterfaces = this.Marshal.CreatePointer();
    if (this.Native.WlanEnumInterfaces(this.Handle, 0, wlanInterfaces).Val != 0) { return (false); }
    var list = wlanInterfaces.Deref();
    if (!list || list.Val == 0) { return (false); }
    try
    {
        if (list.Deref(0, 4).toBuffer().readUInt32LE(0) == 0) { return (false); }
        var info = list.Deref(8, 532);
        return (this.Native.WlanScan(this.Handle, info.Deref(0, 16), 0, 0, 0).Val == 0);
    }
    finally
    {
        this.Native.WlanFreeMemory(list);
    }
}

function AccessPoint(_ssid, _bssid, _rssi, _lq)
{
    this.ssid = _ssid;
    this.bssid = _bssid;
    this.rssi = _rssi;
    this.lq = _lq;
}
AccessPoint.prototype.toString = function()
{
    return (this.ssid + " [" + this.bssid + "]: " + this.lq);
}

function OnNotify(NotificationData)
{
    var parent = this.Parent;
    ++parent._notifyDepth;
    try
    {
        if (parent._closing || !NotificationData || NotificationData.Val == 0) { return; }
        var NotificationSource = NotificationData.Deref(0, 4).toBuffer().readUInt32LE(0);
        var NotificationCode = NotificationData.Deref(4, 4).toBuffer().readUInt32LE(0);
        if (!(NotificationSource & 0X00000008) || NotificationCode != 7) { return; }
        var bss = parent.Marshal.CreatePointer();
        if (parent.Native.GetBSSList(parent.Handle, NotificationData.Deref(8, 16), 0, 3, 0, 0, bss).Val != 0) { return; }
        var list = bss.Deref();
        if (!list || list.Val == 0) { return; }
        var points = [];
        try
        {
            var totalSize = list.Deref(0, 4).toBuffer().readUInt32LE(0);
            if (totalSize < 8) { return; }
            var numItems = list.Deref(4, 4).toBuffer().readUInt32LE(0);
            if (numItems > Math.floor((totalSize - 8) / 360)) { return; }
            for (var i = 0; i < numItems; ++i)
            {
                var item = list.Deref(8 + (360 * i), 360);
                var length = item.Deref(0, 4).toBuffer().readUInt32LE(0);
                if (length > 32) { return; }
                var ssid = length == 0 ? '' : item.Deref(4, length).toBuffer().toString();
                var bssid = item.Deref(40, 6).HexString2;
                var rssi = item.Deref(56, 4).toBuffer().readUInt32LE(0);
                var lq = item.Deref(60, 4).toBuffer().readUInt32LE(0);
                points.push(new AccessPoint(ssid, bssid, rssi, lq));
            }
        }
        finally
        {
            parent.Native.WlanFreeMemory(list);
        }
        for (var j = 0; j < points.length && !parent._closing; ++j)
        {
            parent.emit('Scan', points[j]);
        }
    }
    finally
    {
        --parent._notifyDepth;
    }
}

function shutdown()
{
    this._closing = true;
    if (this._notifyDepth)
    {
        // Unregister waits for native callbacks, so it must run after OnNotify returns.
        if (!this._shutdownPending)
        {
            this._shutdownPending = true;
            var self = this;
            setImmediate(function ()
            {
                self._shutdownPending = false;
                self.shutdown();
            });
        }
        return (false);
    }
    if (!this.Handle) { return (true); }
    if (this._registered)
    {
        if (this.Native.WlanRegisterNotification(this.Handle, 0, 0, 0, 0, 0, 0).Val != 0) { return (false); }
        this._registered = false;
    }
    // Successful unregister has drained callbacks; failed unregister retains the proxy and handle.
    if (this._NOTIFY_PROXY_OBJECT)
    {
        this._NOTIFY_PROXY_OBJECT.Parent = null;
        this._NOTIFY_PROXY_OBJECT = null;
    }
    if (this.Native.WlanCloseHandle(this.Handle, 0).Val != 0) { return (false); }
    this.Handle = null;
    return (true);
}

function Wireless()
{
    var emitterUtils = require('events').inherits(this);

    this.Marshal = require('_GenericMarshal');
    this.Native = this.Marshal.CreateNativeProxy("wlanapi.dll");
    this.Native.CreateMethod("WlanOpenHandle");
    this.Native.CreateMethod("WlanGetNetworkBssList", "GetBSSList");
    this.Native.CreateMethod("WlanRegisterNotification");
    this.Native.CreateMethod("WlanEnumInterfaces");
    this.Native.CreateMethod("WlanScan");
    this.Native.CreateMethod("WlanQueryInterface");
    this.Native.CreateMethod("WlanFreeMemory");
    this.Native.CreateMethod("WlanCloseHandle");
    this.Handle = null;
    this._notifyDepth = 0;
    this._registered = false;
    this._closing = false;
    this.shutdown = shutdown;
    this.on('~', shutdown);

    var negotiated = this.Marshal.CreatePointer();
    var h = this.Marshal.CreatePointer();

    var result = this.Native.WlanOpenHandle(2, 0, negotiated, h).Val;
    if (result != 0) { throw ("WlanOpenHandle: " + result); }
    this.Handle = h.Deref();
    if (!this.Handle || this.Handle.Val == 0) { this.Handle = null; throw ("WlanOpenHandle: NULL handle"); }

    emitterUtils.createEvent('Scan');
    emitterUtils.addMethod('Scan', _Scan);
    try
    {
        this._NOTIFY_PROXY_OBJECT = this.Marshal.CreateCallbackProxy(OnNotify, 2);
        this._NOTIFY_PROXY_OBJECT.Parent = this;
        var PrevSource = this.Marshal.CreatePointer();
        result = this.Native.WlanRegisterNotification(this.Handle, 0X0000FFFF, 0, this._NOTIFY_PROXY_OBJECT.Callback, this._NOTIFY_PROXY_OBJECT.State, 0, PrevSource).Val;
        if (result != 0) { throw ("WlanRegisterNotification: " + result); }
        this._registered = true;
    }
    catch (e)
    {
        this.shutdown();
        throw (e);
    }

    this.GetConnectedNetwork = function ()
    {
        if (this._closing || !this.Handle) { throw ("GetConnectedNetworks: scanner closed"); }
        var interfaces = this.Marshal.CreatePointer();
        var result = this.Native.WlanEnumInterfaces(this.Handle, 0, interfaces).Val;
        if (result != 0) { throw ("WlanEnumInterfaces: " + result); }
        var list = interfaces.Deref();
        if (!list || list.Val == 0) { throw ("WlanEnumInterfaces: NULL list"); }
        try
        {
            if (list.Deref(0, 4).toBuffer().readUInt32LE(0) == 0) { return (null); }
            var info = list.Deref(8, 532);
            if (info.Deref(528, 4).toBuffer().readUInt32LE(0) == 1) // CONNECTED
            {
                var dataSize = this.Marshal.CreatePointer();
                var pData = this.Marshal.CreatePointer();
                var valueType = this.Marshal.CreatePointer();
                result = this.Native.WlanQueryInterface(this.Handle, info.Deref(0, 16), 7, 0, dataSize, pData, valueType).Val;
                if (result != 0) { throw ("WlanQueryInterface: " + result); }
                var data = pData.Deref();
                if (!data || data.Val == 0) { throw ("WlanQueryInterface: NULL data"); }
                try
                {
                    if (dataSize.toBuffer().readUInt32LE(0) < 580) { throw ("WlanQueryInterface: invalid size"); }
                    var length = data.Deref(520, 4).toBuffer().readUInt32LE(0);
                    if (length > 32) { throw ("WlanQueryInterface: invalid SSID length"); }
                    var associatedSSID = length == 0 ? '' : data.Deref(524, length).toBuffer().toString();
                    var bssid = data.Deref(560, 6).HexString;
                    var lq = data.Deref(576, 4).toBuffer().readUInt32LE(0);
                    return (new AccessPoint(associatedSSID, bssid, 0, lq));
                }
                finally
                {
                    this.Native.WlanFreeMemory(data);
                }
            }
            throw ("GetConnectedNetworks: FAILED (not associated to a network)");
        }
        finally
        {
            this.Native.WlanFreeMemory(list);
        }
    };


    return (this);
}

module.exports = new Wireless();
