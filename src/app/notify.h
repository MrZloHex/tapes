/* The system's own notifications: a line of text the desktop shows whatever window is in front.
 * Linux: notify-send (libnotify); macOS: osascript; Windows: the notification area's icon, there only
 * once there was something to say. Where none of these is, nothing is shown and nothing fails. Nothing
 * goes online. Main thread only. app_notify (app.h) is what the views call. */
#ifndef APP_NOTIFY_H
#define APP_NOTIFY_H

#include <SDL3/SDL.h>

/* bad: something needs a hand (stays until it is dismissed, where the desktop does that). */
void notify_show(SDL_Window *win, int bad, const char *title, const char *text);
/* The program ends: its icon in the notification area goes (Windows). */
void notify_quit(void);
/* text with & < > written as the notification markup wants them (cut to fit, never inside one). */
void notify_escape(const char *text, char *out, size_t cap);

#endif
