#include "notify.h"

#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

void notify_escape(const char *text, char *out, size_t cap)
{
    size_t n = 0;
    if (!cap) return;
    for (const char *p = text; *p; p++) {
        const char *r = *p == '&' ? "&amp;" : *p == '<' ? "&lt;" : *p == '>' ? "&gt;" : NULL;
        size_t l = r ? strlen(r) : 1;
        if (n + l >= cap) break;
        memcpy(out + n, r ? r : p, l);
        n += l;
    }
    /* cut inside a letter of several bytes: that letter goes */
    if (text[0]) {
        size_t k = n;
        while (k > 0 && ((unsigned char)out[k - 1] & 0xC0) == 0x80) k--;
        if (k > 0 && ((unsigned char)out[k - 1] & 0xC0) == 0xC0) {
            unsigned char c = (unsigned char)out[k - 1];
            size_t want = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
            if (n - (k - 1) < want) n = k - 1;
        }
    }
    out[n] = 0;
}

#ifdef _WIN32

static NOTIFYICONDATAW nid;
static int have_icon;

static void wide(const char *s, wchar_t *out, int cap)
{
    wchar_t w[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 1024)) w[0] = 0;
    w[1023] = 0;
    int n = 0;
    for (; n < cap - 1 && w[n]; n++) out[n] = w[n];         /* too long: cut */
    out[n] = 0;
}

void notify_show(SDL_Window *win, int bad, const char *title, const char *text)
{
    HWND h = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    if (!h) return;
    if (!have_icon) {
        memset(&nid, 0, sizeof nid);
        nid.cbSize = sizeof nid;
        nid.hWnd = h;
        nid.uID = 1;
        nid.uFlags = NIF_ICON | NIF_TIP;
        nid.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1));     /* tapes.rc's */
        if (!nid.hIcon) nid.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
        wide("Tapes", nid.szTip, (int)(sizeof nid.szTip / sizeof *nid.szTip));
        have_icon = Shell_NotifyIconW(NIM_ADD, &nid) != 0;
        if (!have_icon) return;
    }
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = bad ? NIIF_WARNING : NIIF_INFO;
    wide(title, nid.szInfoTitle, (int)(sizeof nid.szInfoTitle / sizeof *nid.szInfoTitle));
    wide(text, nid.szInfo, (int)(sizeof nid.szInfo / sizeof *nid.szInfo));
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void notify_quit(void)
{
    if (have_icon) Shell_NotifyIconW(NIM_DELETE, &nid);
    have_icon = 0;
}

#else

void notify_show(SDL_Window *win, int bad, const char *title, const char *text)
{
    (void)win;
#ifdef __APPLE__
    /* the words are arguments of the script, never part of it */
    const char *args[] = { "/usr/bin/osascript", "-e", "on run a", "-e",
                           bad ? "display notification (item 2 of a) with title (item 1 of a) sound name \"Basso\""
                               : "display notification (item 2 of a) with title (item 1 of a) sound name \"Glass\"",
                           "-e", "end run", title, text, NULL };
#else
    char body[1200];
    notify_escape(text, body, sizeof body);
    const char *args[] = { "notify-send", "-a", "Tapes", "-i", "media-tape", "-u", bad ? "critical" : "normal", "-h",
                           bad ? "string:sound-name:dialog-warning" : "string:sound-name:complete", "--", title, body,
                           NULL };
#endif
    SDL_PropertiesID p = SDL_CreateProperties();
    SDL_SetPointerProperty(p, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)args);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetBooleanProperty(p, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);      /* nobody waits for it */
    SDL_Process *pr = SDL_CreateProcessWithProperties(p);
    SDL_DestroyProperties(p);
    if (pr) SDL_DestroyProcess(pr);             /* it goes on by itself; NULL: not installed, nothing is shown */
}

void notify_quit(void) {}

#endif
