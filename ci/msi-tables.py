# Prints the tables of an MSI that decide whether it installs (Windows,
# Python <= 3.12: msilib). Used by release.yml to explain a failed install.
import msilib, sys
db = msilib.OpenDatabase(sys.argv[1], msilib.MSIDBOPEN_READONLY)
for t in ("LaunchCondition", "AppSearch", "RegLocator", "DrLocator", "Signature", "CustomAction"):
    print("==", t)
    try:
        v = db.OpenView("SELECT * FROM `%s`" % t)
        v.Execute(None)
    except Exception as e:
        print("  ", e); continue
    while True:
        r = v.Fetch()
        if r is None: break
        n = r.GetFieldCount()
        out = []
        for i in range(1, n + 1):
            try: out.append(r.GetString(i))
            except Exception: out.append(str(r.GetInteger(i)))
        print(" | ".join(out))
