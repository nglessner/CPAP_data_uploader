"""Check the linked CAN paths. Uses no serial or network access."""
import argparse
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
MODES = {"dock": (False, False), "dock_listen": (True, False), "dock_bench": (True, True)}


def check_image(name):
    rx, tx = MODES[name]
    elf = ROOT / ".pio/build" / name / "firmware.elf"
    symbols = subprocess.check_output(["nm", "-C", elf], text=True)
    for expected, names in [
        (True, ("initVariant", "dock::GateDriver::standby()", "dock::GateDriver::trip(char const*)")),
        (rx, ("twai_receive", "twai_driver_install", "twai_start", "dock::GateDriver::listen()")),
        (tx, ("twai_transmit", "dock::sendRead(")),
        (False, ("twai_initiate_recovery", "ArduinoOTA", "NimBLE", "esp_ota_begin")),
    ]:
        for symbol in names:
            if (symbol in symbols) != expected:
                raise SystemExit(f"{elf}: {symbol} expected present={expected}")
    radio = "esp_wifi_start" in symbols
    portal = "httpd_start" in symbols
    if (radio and not tx) or (portal and not radio) or "WiFiGenericClass::mode(" in symbols:
        raise SystemExit(f"{elf}: unexpected radio or setup path")
    print(f"PASS {name}: RX={rx} TX={tx} Wi-Fi={radio} setup={portal}, no recovery, BLE or OTA")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--all", action="store_true", help="also check the two isolated bench builds")
    args = parser.parse_args()
    sites = []
    for folder in ("src", "lib"):
        for p in (ROOT / folder).rglob("*"):
            if p.suffix in {".cpp", ".c", ".h", ".hpp"}:
                sites.extend([p.relative_to(ROOT).as_posix()] * len(re.findall(
                    r"\btwai_transmit\s*\(", p.read_text())))
    if sites != ["src/dock/gate.cpp"]:
        raise SystemExit(f"unexpected TWAI transmit sites: {sites}")
    print("PASS: one guarded TX site in source")
    for name in MODES if args.all else ["dock"]:
        check_image(name)


if __name__ == "__main__":
    main()
