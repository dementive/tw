#!/usr/bin/env python3
"""Makes the add-on's one file, as Firefox takes it: pack.py OUT. The same files give the same bytes."""
import os
import sys
import zipfile

here = os.path.dirname(os.path.abspath(__file__))
with zipfile.ZipFile(sys.argv[1], "w", zipfile.ZIP_DEFLATED) as out:
	for name in ("manifest.json", "back.js", "pointing.js", "page.js", "what.js", "inspect.js", "point.js", "show.js"):
		entry = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))
		entry.compress_type = zipfile.ZIP_DEFLATED
		entry.external_attr = 0o644 << 16
		with open(os.path.join(here, name), "rb") as file:
			out.writestr(entry, file.read())
