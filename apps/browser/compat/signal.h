#ifndef _BROWSER_COMPAT_SIGNAL_H
#define _BROWSER_COMPAT_SIGNAL_H

#define SIGINT  2
#define SIGTERM 15
#define SIGSEGV 11
#define SIGABRT 6

typedef void (*sighandler_t)(int);
#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
#define SIG_ERR ((sighandler_t)-1)
#define signal(sig, handler) ((void)(sig), (void)(handler), SIG_ERR)

#endif
