"""A GTK window with public labels and a protected value for the headless agent test."""
import os

import gi
gi.require_version('Gtk', '3.0')
from gi.repository import Atk, Gtk, GLib


class StaleAccessible(Gtk.ListBoxRowAccessible):
	def do_ref_state_set(self):
		states = Gtk.ListBoxRowAccessible.do_ref_state_set(self)
		states.add_state(Atk.StateType.STALE)
		return states


class StaleRow(Gtk.ListBoxRow):
	pass


StaleRow.set_accessible_type(StaleAccessible)


GLib.set_prgname(os.environ["TW_TEST_APP"])
label = Gtk.Label(label=os.environ["TW_TEST_LABEL"])
if os.environ["TW_TEST_APP"] == "native-decoy":
	label.get_accessible().set_name("x" * 239 + "é still present")
button = Gtk.Button(label="Apply fixture")
button.connect("clicked", lambda *_: label.set_text("Applied fixture"))
password = Gtk.Entry(visibility=False, text="SYNTHETIC-PASSWORD-CANARY")
password.get_accessible().set_name("SYNTHETIC-PASSWORD-LABEL")
entry = Gtk.Entry(text="SYNTHETIC-ENTRY-CANARY")
entry.get_accessible().set_name("SYNTHETIC-ENTRY-LABEL")
hidden = Gtk.Label(label="SYNTHETIC-HIDDEN-CANARY")
listing = Gtk.ListBox()
row = StaleRow() if os.environ["TW_TEST_APP"] == "native-stale" else Gtk.ListBoxRow()
row.get_accessible().set_name("Fixture row")
row.add(Gtk.Button(label="Nested fixture action"))
listing.add(row)
box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
for widget in (button, label, password, entry, listing):
	box.pack_start(widget, True, True, 0)
box.pack_start(hidden, True, True, 0)
window = Gtk.Window(title="Native Fixture")
window.connect("enter-notify-event", lambda *_: print("pointer entered", flush=True))
window.connect("leave-notify-event", lambda *_: print("pointer left", flush=True))
window.add(box)
window.show_all()
hidden.hide()
Gtk.main()
