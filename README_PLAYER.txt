====================================================================
  Chrome64 — Native 64-bit Vulkan Engine Reimplementation for Chrome (2003)
====================================================================

QUICK INSTALL (Copy & Paste)
----------------------------
1. Locate your original Chrome (2003) installation folder
   (the folder containing `game.ini`, `code.pak`, `code_inf.pak`, and `Data\`).
2. Extract ALL files from this archive directly into that folder:
     - Chrome64.exe
     - SDL3.dll
     - jre64\          (bundled 64-bit Java 21 runtime — no Java install needed!)
3. Run `Chrome64.exe`.
   (Your original `Chrome.exe` and `ChromeEngine2.dll` stay completely untouched.)

Requirements:
- Windows 10/11 64-bit with a Vulkan-capable GPU (up-to-date GPU drivers)
- Microsoft Visual C++ 2015-2022 Redistributable (x64)
- Legal copy of Chrome (2003)

Useful Controls & Command-Line Flags:
- F11        : Toggle Classic DX8 1:1 vs Dynamic Vulkan lighting + Graphics Studio overlay
- F12        : Save screenshot + diagnostic report to `captures\`
- Alt+Enter  : Toggle fullscreen / windowed mode
- F5 / F8    : QuickSave / QuickLoad
- CLI flags  : `-windowed`, `--lighting=static`, `--lighting=dynamic`, `-nointro`

Logs are written to `logs\chrome64.log`.

--------------------------------------------------------------------
SZYBKA INSTALACJA (PL — Kopiuj i Wklej)
--------------------------------------------------------------------
1. Znajdź główny folder z oryginalną grą Chrome (2003)
   (ten sam, w którym leżą pliki `game.ini`, `code.pak`, `code_inf.pak` oraz katalog `Data\`).
2. Wypakuj CAŁĄ zawartość tego archiwum bezpośrednio do folderu gry:
     - Chrome64.exe
     - SDL3.dll
     - jre64\          (wbudowana 64-bitowa Java 21 — nie trzeba niczego doinstalowywać!)
3. Uruchom `Chrome64.exe`.
   (Oryginalne pliki `Chrome.exe` i `ChromeEngine2.dll` pozostają nietknięte.)

Skróty klawiszowe:
- F11        : Przełącznik Klasyczny DX8 1:1 <-> Dynamiczny Vulkan + panel Graphics Studio
- F12        : Zrzut ekranu do folderu `captures\`
- Alt+Enter  : Pełny ekran / okno
- F5 / F8    : Szybki zapis / szybkie wczytanie
