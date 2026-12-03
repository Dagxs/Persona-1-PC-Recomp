// A hard crash (an access violation or the like in the runtime or the generated code) writes
// crash.log beside the game, like rt_fatal does for the errors it catches: the exception, where in
// persona1.exe it happened, and the guest function and registers of the running game thread.
// Every thread keeps some stack in reserve so that even a stack overflow gets its log, and the
// console's messages are also written to game.log (the console closes with the game).
#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <io.h>
#include <fcntl.h>

void rt_guest_state(FILE *f);       // rt.c

static LONG WINAPI on_crash(EXCEPTION_POINTERS *ep) {
    FILE *f = fopen("crash.log", "w");
    if (f) {
        EXCEPTION_RECORD *r = ep->ExceptionRecord;
        HMODULE self = GetModuleHandleA(NULL);
        uintptr_t at = (uintptr_t)r->ExceptionAddress;
        fprintf(f, "CRASH: exception %08lx at persona1.exe+%llx", (unsigned long)r->ExceptionCode,
                (unsigned long long)(at - (uintptr_t)self));
        if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
            fprintf(f, " (%s %llx)", r->ExceptionInformation[0] ? "writing" : "reading",
                    (unsigned long long)r->ExceptionInformation[1]);
        fprintf(f, "\n");
        rt_guest_state(f);
        fclose(f);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// every thread: stack kept back for the handler should the thread overflow its own
void rt_crash_thread(void) {
    ULONG keep = 256 * 1024;
    SetThreadStackGuarantee(&keep);
}

// stderr -> the console as before and game.log, through a pipe and a copying thread
static HANDLE console, logfile;
static DWORD WINAPI tee(LPVOID pipe) {
    char buf[4096];
    DWORD n, w;
    while (ReadFile((HANDLE)pipe, buf, sizeof buf, &n, NULL) && n) {
        WriteFile(console, buf, n, &w, NULL);
        WriteFile(logfile, buf, n, &w, NULL);
    }
    return 0;
}

static void tee_stderr(void) {
    console = GetStdHandle(STD_ERROR_HANDLE);
    if (!console || console == INVALID_HANDLE_VALUE || GetFileType(console) == FILE_TYPE_UNKNOWN) {
        // a window-only build (no console of its own): started from a terminal, write there too;
        // otherwise game.log alone
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            freopen("CONOUT$", "w", stdout);
            freopen("CONOUT$", "w", stderr);
            console = GetStdHandle(STD_ERROR_HANDLE);
        } else {
            if (freopen("game.log", "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
            return;
        }
    }
    if (GetFileType(console) != FILE_TYPE_CHAR) return;          // already going to a file (tests)
    logfile = CreateFileA("game.log", GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    if (logfile == INVALID_HANDLE_VALUE) return;
    HANDLE r, w;
    if (!CreatePipe(&r, &w, NULL, 0)) return;
    int fd = _open_osfhandle((intptr_t)w, _O_WRONLY | _O_TEXT);
    if (fd < 0 || _dup2(fd, _fileno(stderr)) < 0) return;
    setvbuf(stderr, NULL, _IONBF, 0);
    CloseHandle(CreateThread(NULL, 0, tee, r, 0, NULL));
}

void rt_crash_install(void) {
    SetUnhandledExceptionFilter(on_crash);
    rt_crash_thread();
    tee_stderr();
}
#else
// Linux and the like: the same with signals. A fatal signal writes crash.log (on an alternate
// stack, so a stack overflow is caught too) and then ends the program as the signal would have;
// stderr goes to game.log as well as to the terminal (or to game.log alone when there is none,
// as when the game is started from a file manager).
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>

void rt_guest_state(FILE *f);       // rt.c

static void on_crash(int sig, siginfo_t *si, void *ctx) {
    FILE *f = fopen("crash.log", "w");
    if (f) {
        Dl_info di;
        void *at = 0;                                // where it happened
#if defined(__x86_64__) && defined(REG_RIP)
        at = (void *)((ucontext_t *)ctx)->uc_mcontext.gregs[REG_RIP];
#else
        (void)ctx;
#endif
        fprintf(f, "CRASH: signal %d (%s)", sig, strsignal(sig));
        if (sig == SIGSEGV || sig == SIGBUS) fprintf(f, " at address %p", si->si_addr);
        if (at && dladdr(at, &di) && di.dli_fbase) fprintf(f, ", at persona1+%llx",
                                                     (unsigned long long)((uintptr_t)at - (uintptr_t)di.dli_fbase));
        fprintf(f, "\n");
        rt_guest_state(f);
        fclose(f);
    }
    fprintf(stderr, "CRASH: signal %d (%s); see crash.log\n", sig, strsignal(sig));
    signal(sig, SIG_DFL);
    raise(sig);
}

// every thread: a stack of its own for the handler
void rt_crash_thread(void) {
    stack_t ss = { .ss_size = 256 * 1024, .ss_flags = 0 };
    ss.ss_sp = malloc(ss.ss_size);
    if (ss.ss_sp) sigaltstack(&ss, NULL);
}

static int tee_from, tee_term;
static FILE *tee_log;
static pthread_t tee_thread;
static void *tee(void *arg) {
    (void)arg;
    char buf[4096];
    ssize_t n;
    while ((n = read(tee_from, buf, sizeof buf)) > 0) {
        if (tee_term >= 0 && write(tee_term, buf, (size_t)n) < 0) tee_term = -1;
        fwrite(buf, 1, (size_t)n, tee_log);
        fflush(tee_log);
    }
    return 0;
}

// at exit: the last lines (a fatal error's) reach game.log before the copying thread goes
static void tee_flush(void) {
    fflush(stderr);
    close(STDERR_FILENO);
    pthread_join(tee_thread, NULL);
}

static void tee_stderr(void) {
    if (!isatty(STDERR_FILENO)) {
        // started without a terminal (a file manager, a desktop entry): game.log alone. Output
        // already sent to a file (the tests' logs) stays where it is.
        struct stat st;
        if (fstat(STDERR_FILENO, &st) == 0 && S_ISREG(st.st_mode)) return;
        if (freopen("game.log", "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
        return;
    }
    tee_log = fopen("game.log", "w");
    if (!tee_log) return;
    int p[2];
    if (pipe(p) < 0) return;
    tee_term = dup(STDERR_FILENO);
    tee_from = p[0];
    if (dup2(p[1], STDERR_FILENO) < 0) return;
    close(p[1]);
    setvbuf(stderr, NULL, _IONBF, 0);
    if (!pthread_create(&tee_thread, NULL, tee, NULL)) atexit(tee_flush);
}

void rt_crash_install(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    for (int k = 0; k < 5; k++) sigaction(sigs[k], &sa, NULL);
    rt_crash_thread();
    tee_stderr();
}
#endif
