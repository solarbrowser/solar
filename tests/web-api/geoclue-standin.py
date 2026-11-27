#!/usr/bin/env python3
"""A stand-in for GeoClue, for trying navigator.geolocation without it (needs python-gobject):

    dbus-run-session -- sh -c 'python3 tests/web-api/geoclue-standin.py & sleep 1; SOLAR_GEOCLUE_BUS=session ./solar http://localhost:8000/geolocation.html'

It says it is at the Galata Tower, give or take 25 metres."""
from gi.repository import Gio, GLib

NODE = Gio.DBusNodeInfo.new_for_xml("""<node>
  <interface name="org.freedesktop.GeoClue2.Manager"><method name="GetClient"><arg type="o" direction="out"/></method></interface>
  <interface name="org.freedesktop.GeoClue2.Client">
    <method name="Start"/><method name="Stop"/>
    <property name="DesktopId" type="s" access="readwrite"/><property name="RequestedAccuracyLevel" type="u" access="readwrite"/><property name="Location" type="o" access="read"/>
  </interface>
  <interface name="org.freedesktop.GeoClue2.Location">
    <property name="Latitude" type="d" access="read"/><property name="Longitude" type="d" access="read"/><property name="Accuracy" type="d" access="read"/>
  </interface>
</node>""")
PLACE = {"Latitude": 41.02563, "Longitude": 28.97417, "Accuracy": 25.0}
state = {"DesktopId": GLib.Variant("s", ""), "RequestedAccuracyLevel": GLib.Variant("u", 0), "Location": GLib.Variant("o", "/")}


def called(connection, sender, path, interface, method, parameters, invocation):
    if method == "GetClient":
        invocation.return_value(GLib.Variant("(o)", ("/org/freedesktop/GeoClue2/Client/1",)))
        return
    where = "/org/freedesktop/GeoClue2/Location/1" if method == "Start" else "/"
    GLib.timeout_add(300, lambda: state.update(Location=GLib.Variant("o", where)) or False)
    print("standin:", method, state["DesktopId"].get_string(), flush=True)
    invocation.return_value(None)


def get(connection, sender, path, interface, name):
    return GLib.Variant("d", PLACE[name]) if name in PLACE else state[name]


def set_(connection, sender, path, interface, name, value):
    state[name] = value
    return True


def on_bus(connection, name):
    for path, interface in (("Manager", "Manager"), ("Client/1", "Client"), ("Location/1", "Location")):
        connection.register_object("/org/freedesktop/GeoClue2/" + path, NODE.lookup_interface("org.freedesktop.GeoClue2." + interface), called, get, set_)


Gio.bus_own_name(Gio.BusType.SESSION, "org.freedesktop.GeoClue2", Gio.BusNameOwnerFlags.NONE, on_bus, None, None)
GLib.MainLoop().run()
