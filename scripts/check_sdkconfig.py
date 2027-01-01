# sdkconfig.<env> wird nur einmal aus sdkconfig.defaults erzeugt und hat danach Vorrang. Spaetere Aenderungen
# an den Vorgaben kaemen sonst nie in der Firmware an. Widerspricht die Datei den Vorgaben, wird sie beiseitegelegt
# und beim Bauen neu erzeugt.
import os

Import("env")  # noqa: F821


def read(path):
    values = {}
    with open(path, encoding="utf-8") as file:
        for line in file:
            line = line.strip()
            if line.startswith("CONFIG_") and "=" in line:
                key, value = line.split("=", 1)
                values[key] = value
            elif line.startswith("# CONFIG_") and line.endswith(" is not set"):
                values[line[2:-len(" is not set")]] = "n"
    return values


root = env.subst("$PROJECT_DIR")  # noqa: F821
generated = os.path.join(root, "sdkconfig." + env.subst("$PIOENV"))  # noqa: F821
if os.path.exists(generated):
    wanted = read(os.path.join(root, "sdkconfig.defaults"))
    actual = read(generated)
    stale = [key for key, value in wanted.items() if actual.get(key, value) != value]
    if stale:
        print("sdkconfig veraltet, wird neu erzeugt (alte Fassung: %s.old):" % os.path.basename(generated))
        for key in stale:
            print("  %s: %s statt %s" % (key, actual[key], wanted[key]))
        os.replace(generated, generated + ".old")
