"""
Okos Növény Monitor - Windows asztali alkalmazás
Lekéri a szenzorértékeket az ESP-01 webszerveréről (/data),
és lehetővé teszi az automata öntözés és a küszöb vezérlését.

Külső csomagot nem igényel (csak beépített Python modulokat használ).
Futtatás: python noveny_monitor.py
"""

import ctypes
import json
import os
import queue
import threading
import time
import tkinter as tk
import urllib.error
import urllib.request

# ── Alapbeállítások ───────────────────────────────────────────
ALAP_URL     = "http://192.168.0.11"
FRISSITES_MS = 5000   # 5 másodpercenként frissít
KONFIG_FAJL  = os.path.join(os.path.dirname(os.path.abspath(__file__)), "noveny_config.json")

# ── Színpaletta ───────────────────────────────────────────────
BG         = "#e8f5e9"
CARD_BG    = "#ffffff"
BORDER     = "#c8e6c9"
ZOLD       = "#2e7d32"
VILAGOS    = "#4caf50"
PIROS      = "#e53935"
NARANCS    = "#ff9800"
SZURKE     = "#757575"
HALVANY    = "#bdbdbd"
TEXT       = "#333333"
SMALL_TEXT = "#666666"


def _windows_dpi_beallitas():
    """Élesebb szöveg Windows nagyítás (DPI scaling) mellett."""
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(1)
    except Exception:
        pass


def _url_normalizalas(szoveg):
    url = szoveg.strip().rstrip("/")
    if url and not url.startswith(("http://", "https://")):
        url = "http://" + url
    return url


def _is_number(val):
    return isinstance(val, (int, float)) and not isinstance(val, bool)


class NovenyMonitor(tk.Tk):
    def __init__(self, auto_start=True):
        super().__init__()
        self.title("Okos Növény Monitor")
        self.configure(bg=BG)
        self.resizable(False, False)

        self._esp_url = self._url_betoltes()
        self._draft_kuszob = None
        self._srv_kuszob = None
        self._frissites_fut = False
        self._running = True
        self._poll_timer = None
        self._msg_timer = None
        self._http_lock = threading.Lock()
        self._queue = queue.Queue()

        self._ui_felepites()
        self._ablak_meretezes()
        self.protocol("WM_DELETE_WINDOW", self._bezaras)

        if auto_start:
            self.after(100, self._queue_ellenorzes)
            self._adatok_lekeres()

    # ═══════════════════════════════════════════════════════════
    #  Konfiguráció
    # ═══════════════════════════════════════════════════════════
    def _url_betoltes(self):
        try:
            with open(KONFIG_FAJL, "r", encoding="utf-8") as f:
                adat = json.load(f)
                url = _url_normalizalas(adat.get("url", ""))
                if url:
                    return url
        except Exception:
            pass
        return ALAP_URL

    def _url_mentes(self):
        uj_url = _url_normalizalas(self._url_var.get())
        if not uj_url:
            self._uzenet("Adj meg egy érvényes címet!", PIROS)
            return
        self._esp_url = uj_url
        self._url_var.set(uj_url)
        try:
            with open(KONFIG_FAJL, "w", encoding="utf-8") as f:
                json.dump({"url": uj_url}, f, ensure_ascii=False, indent=2)
        except Exception:
            pass
        self._uzenet(f"Cím beállítva: {uj_url}", ZOLD)
        self._adatok_lekeres()

    # ═══════════════════════════════════════════════════════════
    #  UI felépítése
    # ═══════════════════════════════════════════════════════════
    def _ui_felepites(self):
        tk.Label(
            self, text="🌿 Okos Növény Rendszer",
            font=("Segoe UI", 15, "bold"), bg=BG, fg=ZOLD
        ).pack(pady=(12, 2))

        self._allapot_label = tk.Label(
            self, text="Kapcsolódás...",
            font=("Segoe UI", 9), bg=BG, fg=SZURKE
        )
        self._allapot_label.pack(pady=(0, 6))

        keret = tk.Frame(self, bg=BG)
        keret.pack(fill="both", expand=True, padx=18)

        # Szenzor kártyák
        self._homo_ertek = self._kartya(keret, "Hőmérséklet", "--", "°C")
        self._para_ertek = self._kartya(keret, "Páratartalom", "--", "%")
        self._talaj_ertek = self._kartya(keret, "Talajnedvesség", "--", "%")

        # Pumpa állapot
        self._pumpa_ertek = self._allapot_kartya(keret, "Pumpa")

        # Auto öntözés kapcsoló
        self._auto_ertek, self._auto_btn = self._kapcsolo_kartya(
            keret, "Auto öntözés", self._auto_valtas
        )

        # Küszöb állítás
        self._kuszob_panel(keret)

        # Üzenetsor
        self._uzenet_label = tk.Label(
            self, text="", font=("Segoe UI", 10, "italic"),
            bg=BG, fg=ZOLD, wraplength=360
        )
        self._uzenet_label.pack(pady=(8, 4))

        # Cím és frissítés sáv
        also = tk.Frame(self, bg=BG)
        also.pack(fill="x", padx=18, pady=(2, 14))

        cim_sor = tk.Frame(also, bg=BG)
        cim_sor.pack(fill="x", pady=(0, 8))
        tk.Label(
            cim_sor, text="Cím:", font=("Segoe UI", 9, "bold"),
            bg=BG, fg=SMALL_TEXT
        ).pack(side="left", padx=(0, 6))

        self._url_var = tk.StringVar(value=self._esp_url)
        url_entry = tk.Entry(
            cim_sor, textvariable=self._url_var,
            font=("Segoe UI", 9), relief="solid", bd=1
        )
        url_entry.pack(side="left", fill="x", expand=True, ipady=2)
        url_entry.bind("<Return>", lambda _e: self._url_mentes())

        tk.Button(
            cim_sor, text="Alkalmaz", font=("Segoe UI", 9, "bold"),
            bg=SZURKE, fg="white", relief="flat", padx=8, pady=2,
            cursor="hand2", command=self._url_mentes
        ).pack(side="left", padx=(6, 0))

        tk.Button(
            also, text="⟳  Frissítés",
            font=("Segoe UI", 10, "bold"), bg=VILAGOS, fg="white",
            relief="flat", padx=14, pady=6, cursor="hand2",
            activebackground=ZOLD, activeforeground="white",
            command=self._adatok_lekeres
        ).pack()

    def _ablak_meretezes(self):
        self.update_idletasks()
        szel = max(390, self.winfo_reqwidth() + 20)
        mag = self.winfo_reqheight()
        x = max(0, (self.winfo_screenwidth() - szel) // 2)
        y = max(0, (self.winfo_screenheight() - mag) // 2)
        self.geometry(f"{szel}x{mag}+{x}+{y}")

    def _kartya(self, szulo, cim, ertek, egyseg):
        f = tk.Frame(szulo, bg=CARD_BG, highlightbackground=BORDER, highlightthickness=1)
        f.pack(fill="x", pady=3)
        tk.Label(
            f, text=cim, font=("Segoe UI", 10, "bold"),
            bg=CARD_BG, fg=ZOLD, anchor="w"
        ).pack(fill="x", padx=14, pady=(6, 0))

        sor = tk.Frame(f, bg=CARD_BG)
        sor.pack(fill="x", padx=14, pady=(0, 6))
        lbl = tk.Label(sor, text=ertek, font=("Segoe UI", 19, "bold"), bg=CARD_BG, fg=TEXT)
        lbl.pack(side="left")
        tk.Label(
            sor, text=f" {egyseg}", font=("Segoe UI", 12),
            bg=CARD_BG, fg=SMALL_TEXT
        ).pack(side="left", anchor="s", pady=(0, 2))
        return lbl

    def _allapot_kartya(self, szulo, cim):
        f = tk.Frame(szulo, bg=CARD_BG, highlightbackground=BORDER, highlightthickness=1)
        f.pack(fill="x", pady=3)
        sor = tk.Frame(f, bg=CARD_BG)
        sor.pack(fill="x", padx=14, pady=7)
        tk.Label(
            sor, text=f"{cim}:", font=("Segoe UI", 10, "bold"),
            bg=CARD_BG, fg=ZOLD
        ).pack(side="left")
        lbl = tk.Label(sor, text="--", font=("Segoe UI", 13, "bold"), bg=CARD_BG, fg=SZURKE)
        lbl.pack(side="right")
        return lbl

    def _kapcsolo_kartya(self, szulo, cim, parancs):
        f = tk.Frame(szulo, bg=CARD_BG, highlightbackground=BORDER, highlightthickness=1)
        f.pack(fill="x", pady=3)
        sor = tk.Frame(f, bg=CARD_BG)
        sor.pack(fill="x", padx=14, pady=6)
        tk.Label(
            sor, text=f"{cim}:", font=("Segoe UI", 10, "bold"),
            bg=CARD_BG, fg=ZOLD
        ).pack(side="left")

        lbl = tk.Label(sor, text="--", font=("Segoe UI", 13, "bold"), bg=CARD_BG, fg=SZURKE)
        lbl.pack(side="left", padx=(8, 0))

        btn = tk.Button(
            sor, text="Váltás",
            font=("Segoe UI", 9, "bold"), bg=VILAGOS, fg="white",
            relief="flat", padx=12, pady=3, cursor="hand2",
            activebackground=ZOLD, activeforeground="white",
            command=parancs
        )
        btn.pack(side="right")
        return lbl, btn

    def _kuszob_panel(self, szulo):
        f = tk.Frame(szulo, bg=CARD_BG, highlightbackground=BORDER, highlightthickness=1)
        f.pack(fill="x", pady=3)
        tk.Label(
            f, text="Auto öntözés határ", font=("Segoe UI", 10, "bold"),
            bg=CARD_BG, fg=ZOLD, anchor="w"
        ).pack(fill="x", padx=14, pady=(6, 2))

        sor = tk.Frame(f, bg=CARD_BG)
        sor.pack(padx=14, pady=(0, 8))

        btn_style = dict(
            font=("Segoe UI", 12, "bold"), width=3,
            relief="flat", cursor="hand2", activeforeground="white"
        )

        tk.Button(
            sor, text="−", bg=NARANCS, fg="white",
            activebackground="#e65100",
            command=lambda: self._kuszob_valtoztat(-5),
            **btn_style
        ).pack(side="left", padx=(0, 8))

        self._kuszob_lbl = tk.Label(
            sor, text="-- %", font=("Segoe UI", 15, "bold"),
            bg=CARD_BG, fg=TEXT, width=6
        )
        self._kuszob_lbl.pack(side="left")

        tk.Button(
            sor, text="+", bg=VILAGOS, fg="white",
            activebackground=ZOLD,
            command=lambda: self._kuszob_valtoztat(5),
            **btn_style
        ).pack(side="left", padx=(8, 10))

        self._mentes_btn = tk.Button(
            sor, text="Mentés",
            font=("Segoe UI", 9, "bold"), bg=HALVANY, fg="white",
            relief="flat", padx=10, pady=4, cursor="hand2",
            state="disabled", command=self._kuszob_mentes
        )
        self._mentes_btn.pack(side="left")

    # ═══════════════════════════════════════════════════════════
    #  HTTP lekérés és sorosított háttérmunka
    # ═══════════════════════════════════════════════════════════
    def _http_get(self, utvonal, timeout=6):
        url = f"{self._esp_url}{utvonal}"
        req = urllib.request.Request(url, headers={"Cache-Control": "no-store"})
        with self._http_lock:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                return resp.read().decode("utf-8", errors="replace")

    def _adatok_lekeres(self):
        if not self._running or self._frissites_fut:
            return
        self._frissites_fut = True
        if self._poll_timer is not None:
            self.after_cancel(self._poll_timer)
            self._poll_timer = None
        threading.Thread(target=self._fetch_worker, daemon=True).start()

    def _fetch_worker(self):
        try:
            szoveg = self._http_get("/data")
            adatok = json.loads(szoveg)
            self._queue.put(("data", (adatok, None)))
        except Exception as e:
            self._queue.put(("data", (None, str(e))))

    def _queue_ellenorzes(self):
        if not self._running:
            return
        while True:
            try:
                tipus, adat = self._queue.get_nowait()
            except queue.Empty:
                break

            if tipus == "data":
                adatok, hiba = adat
                self._frissites_fut = False
                self._megjelenit(adatok, hiba)
                if self._running:
                    self._poll_timer = self.after(FRISSITES_MS, self._adatok_lekeres)
            elif tipus == "cmd_ok":
                sikeres_uzenet, kuszob_ertek = adat
                if kuszob_ertek is not None:
                    self._srv_kuszob = kuszob_ertek
                    if self._draft_kuszob == kuszob_ertek:
                        self._draft_kuszob = None
                    self._kuszob_frissit()
                self._uzenet(sikeres_uzenet, ZOLD)
                self._adatok_lekeres()
            elif tipus == "cmd_err":
                self._uzenet(f"Hiba: {adat}", PIROS)

        if self._running:
            self.after(100, self._queue_ellenorzes)

    # ═══════════════════════════════════════════════════════════
    #  Megjelenítés
    # ═══════════════════════════════════════════════════════════
    def _megjelenit(self, adatok, hiba):
        if hiba or not isinstance(adatok, dict):
            self._allapot_label.config(text=f"Kapcsolati hiba: {hiba}", fg=PIROS)
            return

        most = time.strftime("%H:%M:%S")
        self._allapot_label.config(text=f"Utolsó frissítés: {most}", fg=SZURKE)

        # Hőmérséklet
        t = adatok.get("t")
        self._homo_ertek.config(
            text=f"{t:.1f}" if _is_number(t) else "--",
            fg=PIROS if _is_number(t) and t >= 28 else TEXT
        )

        # Páratartalom
        h = adatok.get("h")
        self._para_ertek.config(
            text=f"{h:.1f}" if _is_number(h) else "--",
            fg=NARANCS if _is_number(h) and h >= 75 else TEXT
        )

        # Talajnedvesség
        m = adatok.get("m")
        if _is_number(m):
            kuszob = self._srv_kuszob if self._srv_kuszob is not None else 35
            self._talaj_ertek.config(
                text=str(int(round(m))),
                fg=PIROS if m < kuszob else VILAGOS
            )
        else:
            self._talaj_ertek.config(text="--", fg=TEXT)

        # Pumpa
        p = adatok.get("p", "--")
        pumpa_szin = VILAGOS if p == "Be" else (NARANCS if p == "Vár..." else SZURKE)
        self._pumpa_ertek.config(text=str(p), fg=pumpa_szin)

        # Auto öntözés
        ao = adatok.get("ao", "--")
        ao_szin = VILAGOS if ao == "Be" else (PIROS if ao == "Ki" else SZURKE)
        self._auto_ertek.config(text=str(ao), fg=ao_szin)

        # Küszöb
        th = adatok.get("th")
        if isinstance(th, int) and not isinstance(th, bool):
            self._srv_kuszob = th
            if self._draft_kuszob == th:
                self._draft_kuszob = None
            self._kuszob_frissit()

    def _kuszob_frissit(self):
        draft = self._draft_kuszob
        srv = self._srv_kuszob
        ertek = draft if draft is not None else srv
        if ertek is None:
            self._kuszob_lbl.config(text="-- %", fg=TEXT)
            self._mentes_btn.config(state="disabled", bg=HALVANY)
            return
        modositott = draft is not None and draft != srv
        self._kuszob_lbl.config(
            text=f"{ertek} %",
            fg=NARANCS if modositott else TEXT
        )
        self._mentes_btn.config(
            state="normal" if modositott else "disabled",
            bg=NARANCS if modositott else HALVANY
        )

    # ═══════════════════════════════════════════════════════════
    #  Gombok
    # ═══════════════════════════════════════════════════════════
    def _auto_valtas(self):
        self._kuldes_hatterben("/auto", "Auto öntözés átkapcsolva!")

    def _kuszob_valtoztat(self, delta):
        if self._draft_kuszob is not None:
            alap = self._draft_kuszob
        elif self._srv_kuszob is not None:
            alap = self._srv_kuszob
        else:
            alap = 35
        self._draft_kuszob = max(0, min(100, alap + delta))
        self._kuszob_frissit()

    def _kuszob_mentes(self):
        if self._draft_kuszob is None or self._draft_kuszob == self._srv_kuszob:
            return
        cel = self._draft_kuszob
        self._kuldes_hatterben(f"/set?v={cel}", f"Küszöb mentve: {cel}%", kuszob_ertek=cel)

    def _kuldes_hatterben(self, utvonal, sikeres_uzenet, kuszob_ertek=None):
        def _thread():
            try:
                self._http_get(utvonal)
                self._queue.put(("cmd_ok", (sikeres_uzenet, kuszob_ertek)))
            except Exception as e:
                self._queue.put(("cmd_err", str(e)))
        threading.Thread(target=_thread, daemon=True).start()

    def _uzenet(self, szoveg, szin=ZOLD, ms=3000):
        if self._msg_timer is not None:
            self.after_cancel(self._msg_timer)
        self._uzenet_label.config(text=szoveg, fg=szin)
        self._msg_timer = self.after(ms, self._uzenet_torles)

    def _uzenet_torles(self):
        self._msg_timer = None
        self._uzenet_label.config(text="")

    def _bezaras(self):
        self._running = False
        if self._poll_timer is not None:
            self.after_cancel(self._poll_timer)
        if self._msg_timer is not None:
            self.after_cancel(self._msg_timer)
        self.destroy()


if __name__ == "__main__":
    _windows_dpi_beallitas()
    app = NovenyMonitor()
    app.mainloop()
