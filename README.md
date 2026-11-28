# 🌿 Okos Növény Rendszer (AP mód + Asztali Monitor)

Arduino Uno és ESP-01 (AT firmware) alapú automata növényfigyelő és -öntöző rendszer **saját Wi-Fi Access Point (AP)** módban. A rendszer otthoni router nélkül is elérhető közvetlenül telefonról vagy számítógépről böngészőben, valamint a mellékelt Python/Tkinter asztali alkalmazásból.

---

## ✨ Főbb funkciók

- **Önálló Wi-Fi Access Point (AP mód):** Az ESP-01 saját WPA2-PSK hálózatot hoz létre (`AT+CWMODE=2`, `AT+CWSAP`), így terepen vagy router nélkül is működik.
- **Környezeti és talajmérés:**
  - Hőmérséklet és páratartalom mérése **DHT22** szenzorral (`5 s`-onként).
  - Talajnedvesség mérése analóg szenzorral (`8` mérés átlagolásával, kalibrálható száraz/vizes határokkal).
  - Hibaszűrés: `3` egymás utáni hibás olvasás után jelzi csak a mérés hiányát (`--` / `null`).
- **Automata öntözés + EEPROM mentés:**
  - Beállítható nedvességi küszöbérték (`0–100%`, alapértelmezett `35%`, EEPROM `0`-s cím).
  - Ki- és bekapcsolható automata öntözés (EEPROM `2`-es cím).
  - Védett öntözési ciklus: `3` másodperces szivattyúfutás (`PUMPA_FUTAS_IDO`), majd `10` perc kötelező szünet (`AUTO_ONTOZES_SZUNET`) két automata öntözés között.
- **Zavarvédett relékapcsolás (Wi-Fi csendre időzítve):**
  - A szivattyú reléje megvárja, amíg nincs aktív ESP kommunikáció és letelt `600 ms` csend (`WIFI_CSEND_IDO`), csökkentve a relékapcsolás miatti feszültségesésből/zavarból adódó ESP-fagyás esélyét (legfeljebb `10 s` várakozási korláttal).
- **ESP-01 őrkutya (watchdog):**
  - `10` másodpercenkénti csend után ellenőrzi az `AT+CIPMUX?` (`+CIPMUX:1`) és `AT+CWMODE?` (`+CWMODE:2`) választ.
  - Ha az ESP nem válaszol (2 próba után sem), hardveresen (`D10` RST lábon) vagy szoftveresen (`AT+RST`) újraindítja és újra felépíti az AP-t és a webszervert.
- **Beépített webes felület + Windows asztali kliens:**
  - Reszponzív magyar weboldal közvetlenül az Arduino Flash memóriájából (`PROGMEM`).
  - Külső Python csomagot nem igénylő asztali alkalmazás ([`App/noveny_monitor.py`](App/noveny_monitor.py)).

---

## 🛠️ Hardver és lábkiosztás

| Komponens | Arduino Uno láb | Megjegyzés |
| --- | --- | --- |
| **DHT22** adat (hőmérséklet / páratartalom) | `D8` | `DHT_PIN` (`DHT22`) |
| **Talajnedvesség-szenzor** (analóg) | `A2` | `TALAJ_PIN` |
| **Relé modul IN1** (szivattyú) | `D7` | `PUMPA_RELE_PIN` (`RELE_ALACSONY_AKTIV = true`) |
| **ESP-01 TX / RX** (`SoftwareSerial`) | `D2` (RX), `D3` (TX) | `9600` baud, javasolt 3,3 V-os szintillesztő |
| **ESP-01 RST** (opcionális hardveres reset) | `D10` | `ESP_RESET_PIN` szintillesztőn át (`-1`-re állítva `AT+RST`-t használ) |

> **Fontos tápellátási megjegyzés:** Az ESP-01 `3,3 V`-ról működik és adás közben nagyobb áramcsúcsokat vesz fel, ezért érdemes stabil, külön `3,3 V`-os tápról járatni (közös GND-vel), az RX/TX/RST vonalakon pedig szintillesztőt alkalmazni.

---

## ⚙️ Konfiguráció (AP és szenzorok)

Az [`okos_noveny_ap/okos_noveny_ap.ino`](okos_noveny_ap/okos_noveny_ap.ino) elején módosíthatók az AP és kalibrációs beállítások:

```cpp
// --- Saját Wi-Fi (Access Point) ---
#define AP_NEV        "OkosNoveny" // Access Point saját neve 
#define AP_JELSZO     "12345678"   // min. 8 karakter WPA2-höz (nyitotthoz: "" és AP_TITKOSITAS 0)
#define AP_CSATORNA   1            // Wi-Fi csatorna (1–13)
#define AP_TITKOSITAS 3            // 0 = nyitott, 2 = WPA_PSK, 3 = WPA2_PSK, 4 = WPA_WPA2_PSK

// --- Kalibráció ---
const int TALAJ_SZARAZ_ERTEK = 490; // Mért nyers érték szárazon
const int TALAJ_VIZES_ERTEK  = 170; // Mért nyers érték vízben
```

---

## 🚀 Telepítés és használat

### 1. Arduino kód feltöltése
1. Nyisd meg az [`okos_noveny_ap/okos_noveny_ap.ino`](okos_noveny_ap/okos_noveny_ap.ino) fájlt az **Arduino IDE**-ben.
2. Telepítsd a szükséges könyvtárat (ha még nincs meg): **DHT sensor library** (`DHT.h`, Adafruit).
3. Válaszd ki az **Arduino Uno** panelt és a megfelelő soros portot, majd töltsd fel a kódot.
4. A Soros Monitoron (`9600` baud) ellenőrizheted az ESP indítását és az `AT+CIFSR` által kiírt AP IP-címet (alapértelmezetten `192.168.4.1`).

### 2. Csatlakozás a növény Wi-Fi hálózatához
1. Csatlakozz telefonról vagy PC-ről az **`OkosNoveny`** Wi-Fi hálózathoz (alap jelszó: **`12345678`**).
2. Nyisd meg a böngészőben a **`http://192.168.4.1`** címet.

> **Tipp telefonon:** Mivel az AP nem ad internetkapcsolatot, a telefon jelezheti, hogy nincs internet ezen a hálózaton – válaszd a *Kapcsolat megtartása* opciót.

### 3. Windows asztali alkalmazás használata (opcionális)
1. Csatlakozz a számítógéppel az `OkosNoveny` Wi-Fi hálózatra.
2. Indítsd el a Tkinter alkalmazást (csak beépített Python modulokat használ):
   ```bash
   python App/noveny_monitor.py
   ```
3. Az alsó **Cím:** mezőbe írd be a **`http://192.168.4.1`** címet, majd kattints az **Alkalmaz** gombra (az app elmenti az `App/noveny_config.json` fájlba).

---

## 🌐 HTTP végpontok

| Végpont | Metódus | Leírás | Példa válasz |
| --- | --- | --- | --- |
| `/` | `GET` | Beépített HTML webes felület | HTML oldal |
| `/data` | `GET` | Aktuális szenzor- és állapotadatok JSON-ben | `{"t":23.5,"h":51.2,"m":42,"p":"Ki","th":35,"ao":"Be"}` |
| `/auto` | `GET` | Automata öntözés ki/be váltása (EEPROM-ba mentve) | `OK` |
| `/set?v=40` | `GET` | Öntözési küszöb beállítása `0–100%` között (EEPROM-ba mentve) | `OK` |

---

## 📁 Fájlstruktúra

- [`noveny_ap/noveny.ino`](noveny_ap/noveny_ap.ino) – Arduino Uno + ESP-01 firmware saját WiFi-re (AP-ra) csatlakozik
- [`noveny_ap/noveny_ap.ino`](noveny_ap/noveny_ap.ino) – Arduino Uno + ESP-01 firmware AP módban
- [`App/noveny_monitor.py`](App/noveny_monitor.py) – Windows Tkinter asztali monitorozó alkalmazás
- [`README.md`](README.md) – Projekt dokumentáció
