#!/usr/bin/env python3
"""A stand-in AirSense 11 on this Linux host's Bluetooth, for testing the
recorder without a machine. Build the firmware with `pio run -e fake`.

Replays recorded minute files (*.cds1s, cpap-relay's spool format) through the
real protocol: session handshake, encryption, therapy events, live stream.

Needs BlueZ, python3-dbus, python3-gi and python3-cryptography.
"""
import argparse
import hashlib
import hmac
import json
import os
from pathlib import Path
import struct
import zlib
from datetime import datetime, timezone

import dbus
import dbus.exceptions
import dbus.mainloop.glib
import dbus.service
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from gi.repository import GLib

CLIENT_ID = "FAKECLIENT01"                      # as in include/secrets_fake.h
MASTER = bytes(range(32))
SERIAL = "00000000000"
SERVICE = "0000fd56-0000-1000-8000-00805f9b34fb"
WRITE = "a6220002-35f1-4b20-afae-cb089d2044aa"
NOTIFY = "a6220003-35f1-4b20-afae-cb089d2044aa"
MAGIC = bytes([0xBE, 0xBA, 0xFE, 0xCA])
PROPS = "org.freedesktop.DBus.Properties"
OM = "org.freedesktop.DBus.ObjectManager"
ROOT = "/as11"
# channel id -> (name, scale)
CHANNELS = {1: ("PatientFlow", 1000), 2: ("MaskPressure", 100), 3: ("MaskPressure-TwoSecond", 100),
            4: ("InspiratoryPressure-TwoSecond", 100), 5: ("ExpiratoryPressure-TwoSecond", 100),
            6: ("Leak", 1000), 7: ("RespiratoryRate", 10), 8: ("TidalVolume", 1000),
            9: ("MinuteVentilation", 100), 10: ("SnoreIndex", 100), 11: ("FlowLimitation", 1000),
            12: ("SpO2", 10), 13: ("HeartRate", 1), 14: ("_TGT", 100)}


def iso(ms):
    return datetime.fromtimestamp(ms / 1000, timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.") + f"{ms % 1000:03d}Z"


def reports(paths):
    """StreamData params, five samples each, that rebuild the recorded blocks."""
    for path in paths:
        data, at = path.read_bytes(), 0
        while at < len(data):
            size, = struct.unpack_from("<I", data, at)
            block = data[at + 4:at + 4 + size]
            at += 4 + size
            channels, interval, start, slen = struct.unpack_from("<BHQB", block, 5)
            pos, values = 17 + slen, {}
            for _ in range(channels):
                cid, _, count = struct.unpack_from("<BBH", block, pos)
                raw = struct.unpack_from(f"<{count}h", block, pos + 4)
                values[cid] = [None if v == -32768 else v / CHANNELS[cid][1] for v in raw]
                pos += 4 + 2 * count
            n = len(values[1])
            for i in range(0, n, 5):
                body = [{CHANNELS[c][0]: values[c][i:i + 5]} for c in (1, 2)]
                if i + 5 >= n:
                    body += [{CHANNELS[c][0]: v} for c, v in values.items() if c > 2]
                yield {"startTime": iso(start + i * interval), "intervalMs": interval, "data": body}


class Machine:
    """The protocol, without Bluetooth."""

    def __init__(self, args, notify):
        self.args, self.notify = args, notify
        self.source = reports(args.blocks)
        self.events = sorted(args.events.read_text().splitlines(),
                             key=lambda e: json.loads(e)["reportTime"]) if args.events else []
        self.therapy, self.sent, self.dropped = False, 0, False
        self.begun = self.finished = False
        self.reset()

    def reset(self):
        self.buf, self.key, self.streaming = b"", None, False

    def send(self, message):
        text = json.dumps(message, separators=(",", ":")).encode()
        kind = 0x0392
        if self.key:
            iv = os.urandom(16)
            plain = struct.pack("<H", len(text)) + text
            plain += b"\0" * (-len(plain) % 16)
            enc = Cipher(algorithms.AES(self.key), modes.CBC(iv)).encryptor()
            text, kind = iv + enc.update(plain) + enc.finalize(), 0x0396
        head = struct.pack("<HHI", kind, len(text), zlib.crc32(text))
        self.notify(MAGIC + head + struct.pack("<I", zlib.crc32(head)) + text)

    def receive(self, data):
        self.buf += data
        while len(self.buf) >= 16:
            assert self.buf[:4] == MAGIC, "the recorder sent a bad frame"
            kind, size, crc = struct.unpack_from("<HHI", self.buf, 4)
            if len(self.buf) < 16 + size:
                return
            text, self.buf = self.buf[16:16 + size], self.buf[16 + size:]
            assert zlib.crc32(text) == crc
            if kind & 4:
                dec = Cipher(algorithms.AES(self.key), modes.CBC(text[:16])).decryptor()
                plain = dec.update(text[16:]) + dec.finalize()
                text = plain[2:2 + struct.unpack_from("<H", plain)[0]]
            self.request(json.loads(text))

    def request(self, m):
        method, params = m["method"], m["params"]
        if method != "Get":
            print("request:", method, flush=True)
        reply = lambda result: self.send({"id": m["id"], "jsonrpc": m["jsonrpc"], "result": result})
        if method == "RequestSession":
            assert params["clientId"] == CLIENT_ID
            self.challenge, self.nonce, self.key = os.urandom(32), os.urandom(16), None
            reply({"challenge": self.challenge.hex().upper(), "nonce": self.nonce.hex().upper()})
        elif method == "CheckSessionIntegrity":
            ok = params["response"] == hmac.new(MASTER, self.challenge, hashlib.sha256).hexdigest().upper()
            reply({"confirmation": ok})
            self.key = hashlib.sha256(MASTER + self.nonce).digest() if ok else None
        elif method == "Get":
            reply({"SerialNumber": SERIAL, "FGState": "Therapy" if self.therapy else "Standby"})
        elif method == "SubscribeEvent":
            reply({})
            if not self.begun:
                self.begun = True
                GLib.timeout_add(int(self.args.start_after * 1000), self.set_therapy, True)
        elif method == "StartStream":
            if "_TGT" in params["dataIds"] and self.args.no_tgt:
                return self.send({"id": m["id"], "jsonrpc": "1.0", "error": {"code": -32602, "message": "bad id"}})
            reply({})
            was, self.streaming = self.streaming, bool(params["dataIds"])
            if self.streaming and not was:
                GLib.timeout_add(max(1, int(200 / self.args.speed)), self.report)
        else:
            raise AssertionError(f"unexpected request {method}")

    def set_therapy(self, on):
        self.therapy = on
        print("therapy", "on" if on else "off", flush=True)
        if self.key:
            self.send({"jsonrpc": "1.0", "method": "EventNotification", "params": {
                "dataId": "FGState", "events": [{"value": "Therapy" if on else "Standby"}]}})
        return False

    def report(self):
        if not self.streaming or not self.key:
            return False
        params = next(self.source, None)
        if params is None:
            self.finished = True
            self.set_therapy(False)
            return False
        self.send({"jsonrpc": "1.0", "method": "StreamData", "params": params})
        while self.events and json.loads(self.events[0])["reportTime"] <= params["startTime"]:
            e = json.loads(self.events.pop(0))
            e.pop("historical", None)
            self.send({"jsonrpc": "1.0", "method": "EventNotification", "params": {
                "dataId": "TherapyEvents-RespiratoryEvents", "events": [e]}})
        self.sent += 1
        if self.sent % 300 == 0:
            print(f"sent {self.sent} reports, at {params['startTime']}", flush=True)
        if self.args.drop_after and not self.dropped and self.sent >= self.args.drop_after * 5:
            self.dropped = True
            print("dropping the link", flush=True)
            self.args.disconnect()
            return False
        return True


class Object(dbus.service.Object):
    """A BlueZ object with fixed properties."""

    def __init__(self, bus, path, interface, props):
        self.path, self.interface, self.props = path, interface, props
        super().__init__(bus, path)

    @dbus.service.method(PROPS, in_signature="s", out_signature="a{sv}")
    def GetAll(self, _interface):
        return self.props

    @dbus.service.signal(PROPS, signature="sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalidated):
        pass


class Application(dbus.service.Object):
    def __init__(self, bus, objects):
        self.objects = objects
        super().__init__(bus, ROOT)

    @dbus.service.method(OM, out_signature="a{oa{sa{sv}}}")
    def GetManagedObjects(self):
        return {dbus.ObjectPath(o.path): {o.interface: o.props} for o in self.objects}


class Characteristic(Object):
    def __init__(self, bus, name, uuid, flags):
        super().__init__(bus, f"{ROOT}/service/{name}", "org.bluez.GattCharacteristic1", {
            "UUID": uuid, "Service": dbus.ObjectPath(f"{ROOT}/service"),
            "Flags": dbus.Array(flags, signature="s")})
        self.on_write = None
        self.mtu = 23

    @dbus.service.method("org.bluez.GattCharacteristic1", in_signature="aya{sv}")
    def WriteValue(self, value, options):
        self.mtu = int(options.get("mtu", self.mtu))
        self.on_write(bytes(value))

    @dbus.service.method("org.bluez.GattCharacteristic1")
    def StartNotify(self):
        print("subscribed", flush=True)

    @dbus.service.method("org.bluez.GattCharacteristic1")
    def StopNotify(self):
        pass


class Advertisement(Object):
    @dbus.service.method("org.bluez.LEAdvertisement1")
    def Release(self):
        pass


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("blocks", type=Path, nargs="+", help="minute files, in order")
    parser.add_argument("--events", type=Path, help="events.jsonl to replay alongside")
    parser.add_argument("--speed", type=float, default=1)
    parser.add_argument("--start-after", type=float, default=3, help="seconds from subscription to therapy")
    parser.add_argument("--drop-after", type=float, default=0, help="drop the link once, this far in (machine seconds)")
    parser.add_argument("--no-tgt", action="store_true", help="refuse the _TGT channel")
    args = parser.parse_args()

    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus, loop = dbus.SystemBus(), GLib.MainLoop()
    managed = dbus.Interface(bus.get_object("org.bluez", "/"), OM).GetManagedObjects()
    adapter = next(p for p, i in managed.items() if "org.bluez.GattManager1" in i)
    peer = {}

    write = Characteristic(bus, "write", WRITE, ["write"])
    notify = Characteristic(bus, "notify", NOTIFY, ["notify"])

    def send(data):
        step = write.mtu - 3
        for at in range(0, len(data), step):
            notify.PropertiesChanged(notify.interface, {"Value": dbus.ByteArray(data[at:at + step])}, [])

    def disconnect():
        if peer:
            dbus.Interface(bus.get_object("org.bluez", peer["path"]), "org.bluez.Device1").Disconnect()

    args.disconnect = disconnect
    machine = Machine(args, send)
    write.on_write = machine.receive

    def changed(interface, props, _invalidated, path):
        if interface != "org.bluez.Device1" or "Connected" not in props:
            return
        print("link", "up" if props["Connected"] else "down", flush=True)
        if props["Connected"]:
            peer["path"] = path
        else:
            peer.clear()
            if machine.finished:
                loop.quit()
        machine.reset()

    bus.add_signal_receiver(changed, "PropertiesChanged", PROPS, path_keyword="path")
    service = Object(bus, f"{ROOT}/service", "org.bluez.GattService1", {"UUID": SERVICE, "Primary": True})
    app = Application(bus, [service, write, notify])
    advert = Advertisement(bus, f"{ROOT}/advert", "org.bluez.LEAdvertisement1", {
        "Type": "peripheral", "LocalName": "ResMed 000000",
        "ServiceUUIDs": dbus.Array([SERVICE], signature="s")})

    fail = lambda e: (print("BlueZ refused:", e, flush=True), loop.quit())
    on = lambda name: dbus.Interface(bus.get_object("org.bluez", adapter), name)
    on("org.bluez.GattManager1").RegisterApplication(app, {}, reply_handler=lambda: None, error_handler=fail)
    on("org.bluez.LEAdvertisingManager1").RegisterAdvertisement(
        advert, {}, reply_handler=lambda: print("advertising", flush=True), error_handler=fail)
    loop.run()


if __name__ == "__main__":
    main()
