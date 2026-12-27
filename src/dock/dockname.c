/* The dock by its names: see dockname.h. */
#include "dockname.h"

#include <stdio.h>
#include <string.h>

#if !defined(_WIN32) && !defined(__APPLE__)
#include <dirent.h>
#endif

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }
static int alnum(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

/* s starts with p, in any case (ASCII). */
static int starts_ci(const char *s, const char *p)
{
    for (; *p; s++, p++)
        if (lower((unsigned char)*s) != lower((unsigned char)*p)) return 0;
    return 1;
}

int dockname_has(const char *s)
{
    if (!s) return 0;
    for (const char *p = s; *p; p++) {
        if (p > s && alnum((unsigned char)p[-1])) continue;
        if (!starts_ci(p, "tapes")) continue;
        char sep = p[5];
        if (sep != ' ' && sep != '_' && sep != '-') continue;
        if (!starts_ci(p + 6, "dock")) continue;
        if (!alnum((unsigned char)p[10])) return 1;
    }
    return 0;
}

int dockname_audio(const char *name, int test_id)
{
    if (!name || starts_ci(name, "monitor of ")) return 0;
    if (dockname_has(name)) return 1;
    return test_id && starts_ci(name, "pid.codes test pid");
}

#if !defined(_WIN32) && !defined(__APPLE__)
/* A one-line sysfs file without its line end; 0 when there is none. */
static int read_line(const char *dir, const char *name, char *out, size_t cap)
{
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(out, (int)cap, f)) out[0] = 0;
    fclose(f);
    out[strcspn(out, "\r\n")] = 0;
    return out[0] != 0;
}
#endif

int dockname_test_id_present(const char *sys)
{
#if !defined(_WIN32) && !defined(__APPLE__)
    char root[1024];
    snprintf(root, sizeof root, "%s/bus/usb/devices", sys ? sys : "/sys");
    DIR *d = opendir(root);
    if (!d) return 0;
    int found = 0;
    struct dirent *e;
    while (!found && (e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' || strchr(e->d_name, ':')) continue;    /* the interfaces (1-2:1.0) have no IDs */
        char dir[1300], v[16], p[16], prod[128];
        snprintf(dir, sizeof dir, "%s/%s", root, e->d_name);
        if (!read_line(dir, "idVendor", v, sizeof v) || !read_line(dir, "idProduct", p, sizeof p)) continue;
        if (strcmp(v, "1209") || strcmp(p, "0001")) continue;
        found = read_line(dir, "product", prod, sizeof prod) && dockname_has(prod);
    }
    closedir(d);
    return found;
#else
    (void)sys;
    return 0;
#endif
}
