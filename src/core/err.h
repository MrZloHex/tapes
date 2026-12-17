/* Error codes shared by all tapecore modules. 0 is success. */
#ifndef TC_ERR_H
#define TC_ERR_H

enum {
    TC_OK = 0,
    TC_E_ARG = -1,      /* invalid argument */
    TC_E_NOMEM = -2,    /* allocation failed */
    TC_E_IO = -3,       /* file read/write failure */
    TC_E_FORMAT = -4,   /* unsupported or corrupt file */
    TC_E_DB = -5,       /* SQLite error */
    TC_E_NOTFOUND = -6  /* no such row */
};

static inline const char *tc_strerror(int code)
{
    switch (code) {
    case TC_OK: return "ok";
    case TC_E_ARG: return "invalid argument";
    case TC_E_NOMEM: return "out of memory";
    case TC_E_IO: return "I/O error";
    case TC_E_FORMAT: return "unsupported or corrupt file";
    case TC_E_DB: return "database error";
    case TC_E_NOTFOUND: return "not found";
    default: return "unknown error";
    }
}

#endif
