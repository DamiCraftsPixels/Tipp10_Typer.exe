#include <windows.h>
#include <windowsx.h>
#include <vector>
#include <string>
#include <thread>
#include <chrono>
#include <fstream> // Für Lizenzdatei-Prüfung
#include <algorithm> // Für std::remove

#include <unknwn.h> 

// C++/WinRT Header
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>

#pragma comment(lib, "windowsapp")
#pragma comment(lib, "msimg32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib") // Für Datei-Attribute

using namespace winrt;
using namespace Windows::Graphics::Imaging;
using namespace Windows::Media::Ocr;
using namespace Windows::Foundation;

struct __declspec(uuid("5b0d3235-4dba-4d44-865e-8f1d0e4fd04d")) __declspec(novtable)
    IMemoryBufferByteAccess : ::IUnknown
{
    virtual HRESULT __stdcall GetBuffer(uint8_t** value, uint32_t* capacity) = 0;
};

// Globale Variablen für die Logik
std::wstring g_extractedText = L"";
int g_kpm = 300;
bool g_isSnipping = false;
RECT g_selectionRect = { 0 };
POINT g_startPoint = { 0 };
HWND g_overlayHwnd = NULL;
HBITMAP g_screenShotBmp = NULL;
bool g_isActivated = false; // Sicherheits-Flag

const std::string g_licenseFile = ".db_license"; // Versteckte Lizenzdatei

// --- LIZENZ-LOGIK ---

// Die mathematische Prüfung des Keys (ohne Server)
bool IsKeyValid(std::string key) {
    // 1. Bereinige den Key (entferne Bindestriche)
    key.erase(std::remove(key.begin(), key.end(), '-'), key.end());

    // 2. Prüfe Länge (muss exakt 16 Zeichen sein)
    if (key.length() != 16) return false;

    int sum = 0;
    // 3. Summiere die ASCII-Werte der ersten 15 Zeichen
    for (int i = 0; i < 15; ++i) {
        sum += (int)key[i];
    }

    // 4. Berechne die erwartete Prüfziffer (Modulo 10)
    int expectedCheckDigit = sum % 10;

    // 5. Vergleiche mit dem tatsächlichen 16. Zeichen
    char actualCheckDigitChar = key[15];
    int actualCheckDigit = actualCheckDigitChar - '0'; // Konvertiere Char '4' zu Int 4

    return (expectedCheckDigit == actualCheckDigit);
}

// Prüft, ob eine gültige Lizenzdatei existiert
bool CheckLocalLicense() {
    std::ifstream file(g_licenseFile);
    if (!file.is_open()) return false;

    std::string storedKey;
    std::getline(file, storedKey);
    file.close();

    return IsKeyValid(storedKey);
}

// Speichert den gültigen Key in einer versteckten Datei
void SaveLicenseLocally(std::string key) {
    std::ofstream file(g_licenseFile);
    if (file.is_open()) {
        file << key;
        file.close();
        // Datei auf "Versteckt" setzen (Attribut)
        SetFileAttributesA(g_licenseFile.c_str(), FILE_ATTRIBUTE_HIDDEN);
    }
}

// Simple GUI-Funktion für die Key-Eingabe beim Start
std::string PromptForKey() {
    char key[100] = { 0 };
    // Ein sehr simples Windows-Eingabefenster (InputBox existiert in reinem C++ leider nicht)
    // Für die Schule reicht diese Methode, um den Key abzufragen.
    int result = MessageBoxA(NULL, "Bitte gib deinen Product Key ein, um den DB-Typer zu aktivieren.\nFormat: XXXX-XXXX-XXXX-XXXX", "Aktivierung erforderlich", MB_OKCANCEL | MB_ICONINFORMATION);

    if (result == IDCANCEL) return "";

    // Da wir keine echte Eingabemaske haben, nutzen wir einen Trick:
    // Wir fordern den User auf, den Key in die Zwischenablage zu kopieren.
    MessageBoxA(NULL, "Kopiere deinen Key jetzt (STRG+C) und klicke auf OK.", "Key aus Zwischenablage lesen", MB_OK);

    // Lies Text aus Zwischenablage
    if (OpenClipboard(NULL)) {
        HANDLE hData = GetClipboardData(CF_TEXT);
        if (hData) {
            char* pszText = static_cast<char*>(GlobalLock(hData));
            if (pszText) {
                strncpy_s(key, pszText, 99);
            }
            GlobalUnlock(hData);
        }
        CloseClipboard();
    }
    return std::string(key);
}

// --- OCR & Screenshot Funktionen (Unverändert) ---

SoftwareBitmap GrabRequiredRegion(RECT rc) {
    if (!g_isActivated) return nullptr; // Sicherheits-Check
    int width = rc.right - rc.left;
    int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) return nullptr;
    HDC hScreenDC = GetDC(NULL);
    HDC hMemoryDC = CreateCompatibleDC(hScreenDC);
    HBITMAP hBitmap = CreateCompatibleBitmap(hScreenDC, width, height);
    HBITMAP hOldBitmap = (HBITMAP)SelectObject(hMemoryDC, hBitmap);
    HDC hScreenshotDC = CreateCompatibleDC(hScreenDC);
    SelectObject(hScreenshotDC, g_screenShotBmp);
    BitBlt(hMemoryDC, 0, 0, width, height, hScreenshotDC, rc.left, rc.top, SRCCOPY);
    BITMAPINFOHEADER bmi = { 0 };
    bmi.biSize = sizeof(BITMAPINFOHEADER);
    bmi.biWidth = width;
    bmi.biHeight = -height;
    bmi.biPlanes = 1;
    bmi.biBitCount = 32;
    bmi.biCompression = BI_RGB;
    std::vector<uint8_t> pixels(width * height * 4);
    GetDIBits(hScreenDC, hBitmap, 0, height, pixels.data(), (BITMAPINFO*)&bmi, DIB_RGB_COLORS);
    SoftwareBitmap softwareBitmap(BitmapPixelFormat::Bgra8, width, height, BitmapAlphaMode::Ignore);
    auto buffer = softwareBitmap.LockBuffer(BitmapBufferAccessMode::Write);
    auto reference = buffer.CreateReference();
    auto byteAccess = reference.as<::IMemoryBufferByteAccess>();
    uint8_t* destPixels = nullptr;
    uint32_t capacity = 0;
    check_hresult(byteAccess->GetBuffer(&destPixels, &capacity));
    memcpy(destPixels, pixels.data(), pixels.size());
    DeleteDC(hScreenshotDC);
    SelectObject(hMemoryDC, hOldBitmap);
    DeleteObject(hBitmap);
    DeleteDC(hMemoryDC);
    ReleaseDC(NULL, hScreenDC);
    return softwareBitmap;
}

IAsyncAction PerformOCRAsync(RECT selection) {
    if (!g_isActivated) co_return; // Sicherheits-Check
    auto bitmap = GrabRequiredRegion(selection);
    if (!bitmap) co_return;
    OcrEngine ocrEngine = OcrEngine::TryCreateFromUserProfileLanguages();
    if (!ocrEngine) co_return;
    OcrResult result = co_await ocrEngine.RecognizeAsync(bitmap);
    g_extractedText = result.Text().c_str();
}

// --- Auto-Typer Funktion (Unverändert) ---

void TypeExtractedText() {
    if (!g_isActivated || g_extractedText.empty()) return; // Sicherheits-Check
    if (g_kpm <= 0) g_kpm = 1;
    int delayMs = 60000 / g_kpm;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    for (wchar_t c : g_extractedText) {
        if (c == L'\r') continue;
        if (c == L'\n') c = L' ';
        INPUT input[2] = { 0 };
        input[0].type = INPUT_KEYBOARD;
        input[0].ki.wScan = c;
        input[0].ki.dwFlags = KEYEVENTF_UNICODE;
        input[1].type = INPUT_KEYBOARD;
        input[1].ki.wScan = c;
        input[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        SendInput(2, input, sizeof(INPUT));
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
    }
}

// --- GUI / Overlay Windows Prozedur (Unverändert) ---

LRESULT CALLBACK OverlayWindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    switch (uMsg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (g_screenShotBmp) {
            HDC hMemDC = CreateCompatibleDC(hdc);
            SelectObject(hMemDC, g_screenShotBmp);
            BitBlt(hdc, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), hMemDC, 0, 0, SRCCOPY);
            DeleteDC(hMemDC);
        }
        HBRUSH hOverlayBrush = CreateSolidBrush(RGB(0, 0, 0));
        RECT clientRect;
        GetClientRect(hwnd, &clientRect);
        HDC hTempDC = CreateCompatibleDC(hdc);
        HBITMAP hTempBmp = CreateCompatibleBitmap(hdc, clientRect.right, clientRect.bottom);
        SelectObject(hTempDC, hTempBmp);
        FillRect(hTempDC, &clientRect, hOverlayBrush);
        BLENDFUNCTION blend = { AC_SRC_OVER, 0, 127, 0 };
        AlphaBlend(hdc, 0, 0, clientRect.right, clientRect.bottom, hTempDC, 0, 0, clientRect.right, clientRect.bottom, blend);
        DeleteObject(hTempBmp);
        DeleteDC(hTempDC);
        DeleteObject(hOverlayBrush);
        if (g_isSnipping && (g_selectionRect.right - g_selectionRect.left > 0)) {
            HBRUSH hFrameBrush = CreateSolidBrush(RGB(0, 120, 215));
            FrameRect(hdc, &g_selectionRect, hFrameBrush);
            DeleteObject(hFrameBrush);
            if (g_screenShotBmp) {
                HDC hOcrMemDC = CreateCompatibleDC(hdc);
                SelectObject(hOcrMemDC, g_screenShotBmp);
                BitBlt(hdc, g_selectionRect.left, g_selectionRect.top,
                    g_selectionRect.right - g_selectionRect.left,
                    g_selectionRect.bottom - g_selectionRect.top,
                    hOcrMemDC, g_selectionRect.left, g_selectionRect.top, SRCCOPY);
                DeleteDC(hOcrMemDC);
            }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: g_isSnipping = true; g_startPoint.x = GET_X_LPARAM(lParam); g_startPoint.y = GET_Y_LPARAM(lParam); g_selectionRect = { g_startPoint.x, g_startPoint.y, g_startPoint.x, g_startPoint.y }; SetCapture(hwnd); return 0;
    case WM_MOUSEMOVE: if (g_isSnipping) { POINT currentPoint; currentPoint.x = GET_X_LPARAM(lParam); currentPoint.y = GET_Y_LPARAM(lParam); g_selectionRect.left = min(g_startPoint.x, currentPoint.x); g_selectionRect.top = min(g_startPoint.y, currentPoint.y); g_selectionRect.right = max(g_startPoint.x, currentPoint.x); g_selectionRect.bottom = max(g_startPoint.y, currentPoint.y); InvalidateRect(hwnd, NULL, FALSE); } return 0;
    case WM_LBUTTONUP: if (g_isSnipping) { g_isSnipping = false; ReleaseCapture(); ShowWindow(hwnd, SW_HIDE); PerformOCRAsync(g_selectionRect); } return 0;
    case WM_KEYDOWN: if (wParam == VK_ESCAPE) { g_isSnipping = false; ReleaseCapture(); ShowWindow(hwnd, SW_HIDE); } return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProc(hwnd, uMsg, wParam, lParam);
}

HBITMAP TakeDesktopScreenshot() {
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    HDC hScreen = GetDC(NULL);
    HDC hDC = CreateCompatibleDC(hScreen);
    HBITMAP hBitmap = CreateCompatibleBitmap(hScreen, w, h);
    HBITMAP hOldBmp = (HBITMAP)SelectObject(hDC, hBitmap);
    BitBlt(hDC, 0, 0, w, h, hScreen, 0, 0, SRCCOPY);
    SelectObject(hDC, hOldBmp);
    DeleteDC(hDC);
    ReleaseDC(NULL, hScreen);
    return hBitmap;
}

// --- Hauptprogramm ---

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
    init_apartment();

    // 1. LIZENZ-CHECK BEIM START
    if (CheckLocalLicense()) {
        g_isActivated = true; // Bereits aktiviert
    }
    else {
        // Nicht aktiviert -> Frage Key ab
        std::string enteredKey = PromptForKey();
        if (enteredKey.empty()) return 0; // User hat abgebrochen

        if (IsKeyValid(enteredKey)) {
            g_isActivated = true;
            SaveLicenseLocally(enteredKey); // Speichere Key für das nächste Mal
            MessageBoxA(NULL, "Vielen Dank! DB-Typer wurde erfolgreich aktiviert.", "Aktivierung erfolgreich", MB_OK | MB_ICONINFORMATION);
        }
        else {
            MessageBoxA(NULL, "Der eingegebene Key ist ungültig.\nBitte wende dich an Damian.", "Fehler", MB_OK | MB_ICONERROR);
            return 0; // Beende Programm
        }
    }

    // 2. HAUPTPROGRAMM STARTET (NUR WENN AKTIVIERT)
    if (!RegisterHotKey(NULL, 1, MOD_WIN | MOD_SHIFT | MOD_NOREPEAT, 'T')) { MessageBox(NULL, L"Hotkey WIN+SHIFT+T belegt.", L"Fehler", MB_ICONERROR); return -1; }
    if (!RegisterHotKey(NULL, 2, MOD_CONTROL | MOD_NOREPEAT, 0xBA)) { MessageBox(NULL, L"Hotkey STRG+Ü belegt.", L"Fehler", MB_ICONERROR); return -1; }

    WNDCLASS wc = { 0 };
    wc.lpfnWndProc = OverlayWindowProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = L"OcrOverlayWindow";
    wc.hCursor = LoadCursor(NULL, IDC_CROSS);
    RegisterClass(&wc);

    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);
    g_overlayHwnd = CreateWindowEx(WS_EX_TOPMOST | WS_EX_LAYERED, L"OcrOverlayWindow", NULL, WS_POPUP, 0, 0, scrW, scrH, NULL, NULL, hInstance, NULL);
    SetLayeredWindowAttributes(g_overlayHwnd, 0, 255, LWA_ALPHA);

    MSG msg = { 0 };
    while (GetMessage(&msg, NULL, 0, 0)) {
        if (msg.message == WM_HOTKEY) {
            if (msg.wParam == 1) { // WIN+SHIFT+T
                if (g_screenShotBmp) DeleteObject(g_screenShotBmp);
                g_screenShotBmp = TakeDesktopScreenshot();
                g_selectionRect = { 0, 0, 0, 0 };
                ShowWindow(g_overlayHwnd, SW_SHOW);
                SetForegroundWindow(g_overlayHwnd);
            }
            else if (msg.wParam == 2) { // STRG+Ü
                // Not-Aus: STRG + Ü + ESC
                if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) {
                    PostQuitMessage(0);
                }
                else {
                    std::thread typingThread(TypeExtractedText);
                    typingThread.detach();
                }
            }
        }
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    UnregisterHotKey(NULL, 1);
    UnregisterHotKey(NULL, 2);
    return (int)msg.wParam;
}