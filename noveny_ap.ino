/*
  Okos Növény Rendszer - Egyszerűsített verzió (Wi-Fi csendre időzített kapcsolás + ESP-őrkutya)
  Arduino Uno + ESP-01 (AT firmware, Saját Wi-Fi / AP mód)
  Szenzorok: DHT22, talajnedvesség
  Kimenetek:
    - Relé IN1 (D7) -> Szivattyú

  Csatlakozás AP módban:
    - Wi-Fi hálózat: OkosNoveny (jelszó: 12345678)
    - Weboldal / API: http://192.168.4.1
*/

#include "DHT.h"
#include <SoftwareSerial.h>
#include <EEPROM.h>

// ===============================================================
//  1. BEÁLLÍTÁSOK
// ===============================================================

// --- Lábkiosztás ---
#define DHT_PIN 8
#define DHT_TIPUS DHT22
#define TALAJ_PIN A2
#define PUMPA_RELE_PIN 7

// --- Saját Wi-Fi (Access Point) ---
#define AP_NEV        "OkosNoveny" // Access Point saját neve 
#define AP_JELSZO     "12345678"   // min. 8 karakter WPA2-höz (nyitotthoz: "" és AP_TITKOSITAS 0)
#define AP_CSATORNA   1            // Wi-Fi csatorna (1–13)
#define AP_TITKOSITAS 3            // 0 = nyitott, 2 = WPA_PSK, 3 = WPA2_PSK, 4 = WPA_WPA2_PSK

// --- Kalibráció ---
const int TALAJ_SZARAZ_ERTEK = 490;      // Mért nyers érték szárazon
const int TALAJ_VIZES_ERTEK  = 170;      // Mért nyers érték vízben

// --- Öntözés ---
const bool RELE_ALACSONY_AKTIV     = true;
bool       autoOntozesEngedelyezve = true;   // EEPROM-ból töltődik be

int ontozesiKuszob = 35;                     // % (EEPROM-ból töltődik be)

// --- Időzítések (milliszekundum) ---
const unsigned long PUMPA_FUTAS_IDO     = 3000UL;   // 3 másodpercig megy
const unsigned long AUTO_ONTOZES_SZUNET = 600000UL; // 10 perc szünet két automata öntözés között
const unsigned long SZENZOR_OLVASAS_IDO = 5000UL;   // 5 másodpercenként mér (az oldal is ennyi időnként frissít)
const unsigned long WIFI_CSEND_IDO      = 600UL;    // Ennyi Wi-Fi csend után kapcsolhat be a relé
const unsigned long MAX_CSEND_VARAKOZAS = 10000UL;  // Legfeljebb ennyit vár a csendre, utána mégis kapcsol

// --- ESP-01 felügyelet ---
const unsigned long ESP_ELLENORZES_IDO = 10000UL;   // ennyi csend után ellenőrzi, hogy az ESP él-e
const int8_t ESP_RESET_PIN = 10;                    // ESP RST lába a szintillesztőn át

// ===============================================================
//  2. MÉRÉSEK
// ===============================================================

// Egy mért szenzorérték (NAN = még nincs érvényes mérés)
struct SzenzorErtek {
  float aktualis;
  uint8_t hibasMeresek;

  void frissit(float ujErtek) {
    if (isnan(ujErtek)) {
      if (hibasMeresek < 3) hibasMeresek++;
      if (hibasMeresek >= 3) aktualis = NAN;   // csak 3 egymás utáni hiba után lesz "--"
      return;
    }
    hibasMeresek = 0;
    aktualis = ujErtek;
  }
};

DHT dht(DHT_PIN, DHT_TIPUS);
SoftwareSerial espSerial(2, 3);

SzenzorErtek homerseklet    = {NAN, 0};
SzenzorErtek paratartalom   = {NAN, 0};
SzenzorErtek talajNedvesseg = {NAN, 0};
unsigned long utolsoSzenzorOlvasas = 0;

int talajNedvessegMeres() {
  long osszeg = 0;
  for (uint8_t i = 0; i < 8; i++) {
    osszeg += analogRead(TALAJ_PIN);
    delay(2);
  }
  int szazalek = map(osszeg / 8, TALAJ_SZARAZ_ERTEK, TALAJ_VIZES_ERTEK, 0, 100);
  return constrain(szazalek, 0, 100);
}

void szenzorokOlvasasa() {
  utolsoSzenzorOlvasas = millis();
  homerseklet.frissit(dht.readTemperature());
  paratartalom.frissit(dht.readHumidity());
  talajNedvesseg.frissit(talajNedvessegMeres());
}

// ===============================================================
//  3. AKTUÁTOR (Szivattyú)
// ===============================================================

// Wi-Fi állapot: a relé csak csendben kapcsolhat be
bool wifiAktiv = false;                          // igaz: éppen az ESP-vel beszélünk
unsigned long utolsoWifiAktivIdo = 0;            // az utolsó ESP-forgalom ideje

bool pumpaBe = false;
bool pumpaInditasVarakozik = false;
unsigned long pumpaKerveIdeje = 0;
bool voltMarAutoOntozes = false;
unsigned long pumpaIndulasiIdo = 0;
unsigned long utolsoAutoOntozesIdo = 0;

// Igaz, ha nincs Wi-Fi forgalom, és az utolsó óta eltelt WIFI_CSEND_IDO
bool wifiCsendVan() {
  return !wifiAktiv && !espSerial.available() && (millis() - utolsoWifiAktivIdo >= WIFI_CSEND_IDO);
}

// Igaz, ha most be szabad kapcsolni a relét: csend van, vagy a kérés már MAX_CSEND_VARAKOZAS ideje vár
bool kapcsolhatok(unsigned long kerveIdeje) {
  if (wifiCsendVan()) return true;
  if (millis() - kerveIdeje >= MAX_CSEND_VARAKOZAS) {
    Serial.println(F("Nincs Wi-Fi csend, a kapcsolas igy is megtortenik"));
    return true;
  }
  return false;
}

// --- Szivattyú ---
void pumpaAllitas(bool bekapcsol) {
  pumpaBe = bekapcsol;
  digitalWrite(PUMPA_RELE_PIN, (bekapcsol != RELE_ALACSONY_AKTIV) ? HIGH : LOW);
  Serial.println(bekapcsol ? F("Szivattyu be") : F("Szivattyu ki"));
}

void pumpaInditas() {
  if (pumpaBe) return;
  pumpaIndulasiIdo = millis();
  pumpaAllitas(true);
}

// Indítási kérés: a szivattyú csendben indul el
void pumpaIndulasKeres() {
  if (pumpaBe || pumpaInditasVarakozik) return;
  pumpaInditasVarakozik = true;
  pumpaKerveIdeje = millis();
}

void pumpaAllapotFrissites() {
  unsigned long most = millis();

  // Leállítás: ez mindig fut, kommunikáció közben is
  if (pumpaBe) {
    if (most - pumpaIndulasiIdo >= PUMPA_FUTAS_IDO) {
      pumpaAllitas(false);
      utolsoAutoOntozesIdo = most;
      voltMarAutoOntozes = true;
    }
    return;
  }

  // Ha közben kikapcsolták az automata öntözést, ne induljon el a várakozó kérés
  if (!autoOntozesEngedelyezve) {
    pumpaInditasVarakozik = false;
    return;
  }

  // Ha el van ütemezve az indítás, megvárjuk a Wi-Fi csendet
  if (pumpaInditasVarakozik) {
    if (kapcsolhatok(pumpaKerveIdeje)) {
      pumpaInditasVarakozik = false;
      pumpaInditas();
    }
    return;
  }

  bool szunetLetelt = !voltMarAutoOntozes || (most - utolsoAutoOntozesIdo >= AUTO_ONTOZES_SZUNET);
  if (szunetLetelt && !isnan(talajNedvesseg.aktualis) && talajNedvesseg.aktualis < ontozesiKuszob) {
    pumpaIndulasKeres();
    Serial.println(F("Auto ontozes utemezve (varakozas Wi-Fi csendre)..."));
  }
}

void kimenetekKezelese() {
  pumpaAllapotFrissites();
}

// Várakozás, amely alatt a szivattyú leállítása is fut
void varakozasMs(unsigned long ms) {
  unsigned long indulas = millis();
  while (millis() - indulas < ms) kimenetekKezelese();
}

// A pumpa állapotszövege az oldalnak
const char* pumpaSzoveg() { return pumpaBe ? "Be" : (pumpaInditasVarakozik ? "Vár..." : "Ki"); }

// ===============================================================
//  4. ESP-01 KOMMUNIKÁCIÓ
// ===============================================================

unsigned long utolsoEspAktivitas = 0;            // az utolsó sikeres kérés / ellenőrzés ideje
unsigned int  espUjraindulasok = 0;

bool varakozasKifejezesre(const char* cel, unsigned long idokorlatMs) {
  size_t hossza = strlen(cel);
  size_t egyezik = 0;
  unsigned long indulas = millis();
  while (millis() - indulas < idokorlatMs) {
    kimenetekKezelese();
    while (espSerial.available()) {
      utolsoWifiAktivIdo = millis();
      char c = espSerial.read();
      if (c == cel[egyezik]) {
        if (++egyezik == hossza) return true;
      } else {
        egyezik = (c == cel[0]) ? 1 : 0;
      }
    }
  }
  return false;
}

size_t beolvasasKarakterig(char lezaro, char* puffer, size_t maxHossz, unsigned long idokorlatMs) {
  size_t n = 0;
  unsigned long indulas = millis();
  while (millis() - indulas < idokorlatMs) {
    kimenetekKezelese();
    while (espSerial.available()) {
      utolsoWifiAktivIdo = millis();
      char c = espSerial.read();
      if (c == lezaro) { puffer[n] = '\0'; return n; }
      if (n < maxHossz - 1) puffer[n++] = c;
    }
  }
  puffer[n] = '\0';
  return n;
}

void feleslegUritese(unsigned long csendMs) {
  unsigned long indulas = millis();
  unsigned long utolso = indulas;
  while (millis() - utolso < csendMs && millis() - indulas < 1000UL) {
    kimenetekKezelese();
    while (espSerial.available()) {
      espSerial.read();
      utolso = millis();
      utolsoWifiAktivIdo = utolso;
    }
  }
}

bool parancsKuldese(const char* parancs, const char* elvart, unsigned long idokorlatMs) {
  while (espSerial.available()) espSerial.read();
  espSerial.println(parancs);
  bool sikeres = varakozasKifejezesre(elvart, idokorlatMs);
  Serial.print(parancs);
  Serial.println(sikeres ? F("  -> OK") : F("  -> HIBA / nincs valasz"));
  return sikeres;
}

// Ha az adatküldés hibás volt, a következő ciklusban rögtön ellenőrizzük, hogy az ESP él-e
void espEllenorzestKerek() {
  utolsoEspAktivitas = millis() - ESP_ELLENORZES_IDO;
}

bool adatDarabKuldese(uint8_t azonosito, const char* adat, size_t hossz) {
  while (espSerial.available()) espSerial.read();
  espSerial.print(F("AT+CIPSEND="));
  espSerial.print(azonosito);
  espSerial.print(',');
  espSerial.println(hossz);
  if (!varakozasKifejezesre(">", 1000)) { espEllenorzestKerek(); return false; }
  espSerial.write((const uint8_t*)adat, hossz);
  if (!varakozasKifejezesre("SEND OK", 1500)) { espEllenorzestKerek(); return false; }
  return true;
}

bool memoriaSzovegKuldese(uint8_t azonosito, const char* szovegMutato, size_t hossz) {
  char puffer[256];
  while (hossz > 0) {
    size_t n = (hossz < sizeof(puffer)) ? hossz : sizeof(puffer);
    memcpy_P(puffer, szovegMutato, n);
    if (!adatDarabKuldese(azonosito, puffer, n)) return false;
    szovegMutato += n;
    hossz -= n;
  }
  return true;
}

void kapcsolatLezarasa(uint8_t azonosito) {
  espSerial.print(F("AT+CIPCLOSE="));
  espSerial.println(azonosito);
  feleslegUritese(50);
}

// Opcionális hardveres reset az ESP RST lábán (csak LOW-ra húzzuk, vagy elengedjük)
void espHardveresReset() {
  if (ESP_RESET_PIN < 0) return;
  pinMode(ESP_RESET_PIN, OUTPUT);
  digitalWrite(ESP_RESET_PIN, LOW);
  varakozasMs(100);
  pinMode(ESP_RESET_PIN, INPUT);                 // elengedjük (a szintillesztő felhúzza 3,3 V-ra)
}

void espIpKiirasa() {
  while (espSerial.available()) espSerial.read();
  espSerial.println(F("AT+CIFSR"));
  unsigned long indulas = millis();
  Serial.println(F("ESP AP halozati adatok:"));
  while (millis() - indulas < 1500UL) {
    kimenetekKezelese();
    while (espSerial.available()) {
      Serial.write(espSerial.read());
    }
  }
  Serial.println();
}

// Az ESP indítása / újraindítása: saját Wi-Fi AP és webszerver indítása
void espInditas() {
  wifiAktiv = true;                              // közben semmi nem kapcsol be

  if (ESP_RESET_PIN >= 0) {
    espHardveresReset();
    varakozasKifejezesre("ready", 5000);
  } else {
    parancsKuldese("AT+RST", "ready", 5000);
  }
  varakozasMs(1000);

  char parancsCs[128];
  parancsKuldese("ATE0", "OK", 1000);              // echo kikapcsolása
  parancsKuldese("AT+CWMODE=2", "OK", 2000);       // Access Point (AP) mód
  snprintf(parancsCs, sizeof(parancsCs),
           "AT+CWSAP=\"%s\",\"%s\",%d,%d",
           AP_NEV, AP_JELSZO, AP_CSATORNA, AP_TITKOSITAS);
  parancsKuldese(parancsCs, "OK", 5000);           // saját Wi-Fi hálózat létrehozása
  espIpKiirasa();                                  // AP IP-cím kiírása a Soros Monitorra (alapból 192.168.4.1)
  parancsKuldese("AT+CIPMUX=1", "OK", 2000);       // több kapcsolat
  parancsKuldese("AT+CIPSERVER=1,80", "OK", 2000); // szerver a 80-as porton
  parancsKuldese("AT+CIPSTO=10", "OK", 2000);      // beragadt kapcsolatok 10 mp után bezáródnak

  utolsoEspAktivitas = millis();
  utolsoWifiAktivIdo = millis();
  wifiAktiv = false;
}

// Él-e az ESP, többkapcsolatos módban van-e, és aktív-e az AP mód?
bool espValaszol() {
  while (espSerial.available()) espSerial.read();
  espSerial.println(F("AT+CIPMUX?"));
  if (!varakozasKifejezesre("+CIPMUX:1", 1000)) return false;
  feleslegUritese(50);

  espSerial.println(F("AT+CWMODE?"));
  bool apMod = varakozasKifejezesre("+CWMODE:2", 1000);
  feleslegUritese(50);
  return apMod;
}

// Ha ESP_ELLENORZES_IDO ideje nem volt kérés, megnézzük, hogy az ESP él-e; ha nem, újraindítjuk
void espEllenorzes() {
  if (millis() - utolsoEspAktivitas < ESP_ELLENORZES_IDO) return;
  if (wifiAktiv || espSerial.available()) return;   // van forgalom, ne zavarjuk

  wifiAktiv = true;
  bool el = espValaszol() || espValaszol();         // két próba
  if (el) {
    utolsoEspAktivitas = millis();
  } else {
    espUjraindulasok++;
    Serial.print(F("ESP nem valaszol - ujrainditas, szam: "));
    Serial.println(espUjraindulasok);
    espInditas();
  }
  utolsoWifiAktivIdo = millis();
  wifiAktiv = false;
}

// ===============================================================
//  5. WEBOLDAL ÉS VÁLASZOK
// ===============================================================

const char WEBOLDAL_HTML[] PROGMEM =
  "HTTP/1.1 200 OK\r\n"
  "Content-Type: text/html; charset=utf-8\r\n"
  "Connection: close\r\n\r\n"
  "<!DOCTYPE html><html><head><meta charset=utf-8>"
  "<meta name=viewport content='width=device-width,initial-scale=1'>"
  "<title>Növény Monitor</title><style>"
  "body{font-family:'Segoe UI',Tahoma,sans-serif;background:#e8f5e9;color:#333;text-align:center;margin:0;padding:20px}"
  "h1{color:#2e7d32;font-size:24px;margin-bottom:20px}"
  "p{background:#fff;padding:12px;border-radius:10px;box-shadow:0 4px 6px rgba(0,0,0,.05);margin:10px auto;max-width:340px;font-size:17px;border-left:5px solid #4caf50}"
  "b{color:#2e7d32}"
  "button{font-size:16px;padding:10px 20px;border:0;border-radius:8px;background:#4caf50;color:#fff;margin:5px}"
  "button.sm{padding:5px 15px;margin:4px 4px 0;font-weight:bold}"
  "button:disabled{background:#bdbdbd}"
  "#msg{margin-top:15px;font-size:16px;color:#2e7d32;min-height:22px}"
  "</style></head><body>"
  "<h1>&#127807; Okos Növény Rendszer</h1>"
  "<p><b>Hőmérséklet:</b> <span id=t>--</span> &deg;C</p>"
  "<p><b>Páratartalom:</b> <span id=h>--</span> %</p>"
  "<p><b>Talajnedvesség:</b> <span id=m>--</span> %</p>"
  "<p><b>Auto öntözés:</b> <span id=ao>--</span> <button class=sm onclick=toggleAuto()>Váltás</button></p>"
  "<p><b>Auto öntözés határ:</b><br><button class=sm onclick=chg(-5)>-</button> <b id=th>--</b> % <button class=sm onclick=chg(5)>+</button> <button class=sm id=sv onclick=saveTh() disabled>Mentés</button></p>"
  "<p><b>Pumpa:</b> <span id=p>--</span></p>"
  "<div id=msg></div>"
  "<script>"
  "var busy=0,jobs=[],srv=null,draft=null,hold=0,tm;"
  "function set(i,v){var e=document.getElementById(i);if(e)e.textContent=v===null?'--':v}"
  "function show(){var e=document.getElementById('th'),b=document.getElementById('sv'),"
  "v=draft!==null?draft:srv,mod=draft!==null&&draft!==srv;"
  "e.textContent=v===null?'--':v;b.disabled=!mod;b.style.background=mod?'#ff9800':''}"
  "function upd(s){var j=JSON.parse(s);"
  "if('th' in j){srv=j.th;if(draft===srv)draft=null;delete j.th}"
  "if(j.p&&j.p!='Ki')hold=Date.now()+4500;"
  "for(const k in j)set(k,j[k]);"
  "show()}"
  "function msg(t,ms){var m=document.getElementById('msg');m.textContent=t;clearTimeout(tm);tm=setTimeout(()=>{m.textContent=''},ms)}"
  "function chg(d){var v=draft!==null?draft:srv;if(v===null)return;draft=Math.max(0,Math.min(100,v+d));show()}"
  "function saveTh(){if(draft!==null&&draft!==srv)ask('/set?v='+draft)}"
  "function toggleAuto(){ask('/auto')}"
  "function run(){if(busy)return;if(!jobs.length&&Date.now()<hold)return;"
  "var u=jobs.shift()||'/data',c=new AbortController(),to=setTimeout(()=>c.abort(),6000);busy=1;"
  "fetch(u,{cache:'no-store',signal:c.signal}).then(r=>r.text()).then(s=>{"
  "if(u=='/data')upd(s);else{"
  "if(u=='/auto')msg('Auto öntözés állapota megváltoztatva!',2000);"
  "else if(u.indexOf('/set')==0){srv=+u.split('=')[1];if(draft===srv)draft=null;show();msg('Küszöb mentve!',2000)}"
  "if(!jobs.length)jobs.push('/data')}})"
  ".catch(()=>{if(u!='/data')msg('Nincs kapcsolat, próbáld újra',4000)})"
  ".finally(()=>{clearTimeout(to);busy=0;if(jobs.length)run()})}"
  "function ask(u){if(u.indexOf('/set')==0)jobs=jobs.filter(x=>x.indexOf('/set')!=0);if(jobs.indexOf(u)<0)jobs.push(u);run()}"
  "run();setInterval(run,5000)"
  "</script></body></html>";

const char NEM_TALALHATO_HTML[] PROGMEM =
  "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";

void formatirozas(char* kimenet, float ertek, uint8_t tizedesek) {
  if (isnan(ertek)) strcpy(kimenet, "null");
  else dtostrf(ertek, 1, tizedesek, kimenet);
}

void adatokKuldese(uint8_t azonosito) {
  char t[10], h[10], m[10];
  formatirozas(t, homerseklet.aktualis, 1);
  formatirozas(h, paratartalom.aktualis, 1);
  formatirozas(m, talajNedvesseg.aktualis, 0);

  char valasz[180];
  int n = snprintf_P(valasz, sizeof(valasz),
    PSTR("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n"
         "{\"t\":%s,\"h\":%s,\"m\":%s,\"p\":\"%s\",\"th\":%d,\"ao\":\"%s\"}"),
    t, h, m,
    pumpaSzoveg(),
    ontozesiKuszob,
    autoOntozesEngedelyezve ? "Be" : "Ki");

  if (n > 0) {
    size_t kuldendoHossz = (n < (int)sizeof(valasz)) ? n : (sizeof(valasz) - 1);
    adatDarabKuldese(azonosito, valasz, kuldendoHossz);
  }
}

void szovegKuldese(uint8_t azonosito, const char* uzenet) {
  char valasz[112];
  int n = snprintf_P(valasz, sizeof(valasz),
    PSTR("HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\n%s"), uzenet);

  if (n > 0 && n < (int)sizeof(valasz)) adatDarabKuldese(azonosito, valasz, n);
}

bool ezzelKezdodik(const char* bemenet, const char* prefix_P) {
  return strncmp_P(bemenet, prefix_P, strlen_P(prefix_P)) == 0;
}

void bejovoKeresKezelese() {
  if (!espSerial.available()) return;
  utolsoWifiAktivIdo = millis();
  if (!varakozasKifejezesre("+IPD,", 500)) {
    utolsoWifiAktivIdo = millis();
    return;
  }
  utolsoEspAktivitas = millis();                   // az ESP biztosan él

  char fejlec[12];
  if (beolvasasKarakterig(':', fejlec, sizeof(fejlec), 300) == 0) {
    utolsoWifiAktivIdo = millis();
    return;
  }
  if (fejlec[0] < '0' || fejlec[0] > '4') {
    utolsoWifiAktivIdo = millis();
    return;
  }
  uint8_t azonosito = fejlec[0] - '0';

  wifiAktiv = true;

  char sor[40];
  beolvasasKarakterig('\n', sor, sizeof(sor), 300);
  feleslegUritese(100);

  Serial.print(F("Keres: "));
  Serial.println(sor);

  if (ezzelKezdodik(sor, PSTR("GET /data"))) {
    adatokKuldese(azonosito);
  } else if (ezzelKezdodik(sor, PSTR("GET /auto"))) {
    autoOntozesEngedelyezve = !autoOntozesEngedelyezve;
    EEPROM.update(2, autoOntozesEngedelyezve ? 1 : 0);
    Serial.print(F("Auto ontozes: "));
    Serial.println(autoOntozesEngedelyezve ? F("be") : F("ki"));
    szovegKuldese(azonosito, "OK");
  } else if (ezzelKezdodik(sor, PSTR("GET /set?v="))) {
    int ujErtek = atoi(sor + 11);
    if (ujErtek >= 0 && ujErtek <= 100) {
      ontozesiKuszob = ujErtek;
      EEPROM.put(0, ontozesiKuszob);
      Serial.print(F("Uj kuszob beallitva: "));
      Serial.println(ontozesiKuszob);
    }
    szovegKuldese(azonosito, "OK");
  } else if (ezzelKezdodik(sor, PSTR("GET / "))) {
    memoriaSzovegKuldese(azonosito, WEBOLDAL_HTML, sizeof(WEBOLDAL_HTML) - 1);
  } else {
    memoriaSzovegKuldese(azonosito, NEM_TALALHATO_HTML, sizeof(NEM_TALALHATO_HTML) - 1);
  }

  kapcsolatLezarasa(azonosito);
  wifiAktiv = false;
  utolsoWifiAktivIdo = millis();
}

// ===============================================================
//  6. SETUP ÉS LOOP
// ===============================================================

void setup() {
  digitalWrite(PUMPA_RELE_PIN, RELE_ALACSONY_AKTIV ? HIGH : LOW);
  pinMode(PUMPA_RELE_PIN, OUTPUT);

  Serial.begin(9600);
  espSerial.begin(9600);
  dht.begin();

  // Öntözési küszöb beolvasása az EEPROM-ból (0-s cím)
  EEPROM.get(0, ontozesiKuszob);
  if (ontozesiKuszob < 0 || ontozesiKuszob > 100) {
    ontozesiKuszob = 35;
    EEPROM.put(0, ontozesiKuszob);
  }

  // Auto öntözés állapotának beolvasása az EEPROM-ból (2-es cím)
  byte eepromVal = EEPROM.read(2);
  if (eepromVal > 1) {                             // üres / gyári EEPROM esetén bekapcsolva indul
    autoOntozesEngedelyezve = true;
    EEPROM.write(2, 1);
  } else {
    autoOntozesEngedelyezve = (eepromVal == 1);
  }

  Serial.println(F("Szenzoros AP WebSzerver inditasa..."));
  espInditas();

  szenzorokOlvasasa();

  Serial.println(F("Rendszer keszen all!"));
}

void loop() {
  if (espSerial.available()) utolsoWifiAktivIdo = millis();
  if (millis() - utolsoSzenzorOlvasas >= SZENZOR_OLVASAS_IDO) szenzorokOlvasasa();
  kimenetekKezelese();
  bejovoKeresKezelese();
  espEllenorzes();
}
