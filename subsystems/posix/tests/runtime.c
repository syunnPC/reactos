/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Thread, signal, terminal and process integration tests
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define CHECK(expr)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(expr))                                                                                                   \
        {                                                                                                              \
            fprintf(stderr, "runtime line %d: %s (errno %d)\n", __LINE__, #expr, errno);                               \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)

static pthread_mutex_t Mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t Ready = PTHREAD_COND_INITIALIZER;
static pthread_cond_t Go = PTHREAD_COND_INITIALIZER;
static pthread_rwlock_t Lock = PTHREAD_RWLOCK_INITIALIZER;
static pthread_once_t Once = PTHREAD_ONCE_INIT;
static pthread_key_t Key;
static int Started, Released, Initialized, Destroyed;
static volatile sig_atomic_t Caught;
static pthread_t Receiver;

static void
Initialize(void)
{
    ++Initialized;
}

static void
Destroy(void *Value)
{
    pthread_mutex_lock(&Mutex);
    if (Value == &Key && !pthread_getspecific(Key))
        ++Destroyed;
    pthread_cond_signal(&Ready);
    pthread_mutex_unlock(&Mutex);
}

static void *
Worker(void *Value)
{
    if (pthread_once(&Once, Initialize) || pthread_setspecific(Key, &Key) || pthread_getspecific(Key) != &Key)
        return NULL;
    pthread_mutex_lock(&Mutex);
    ++Started;
    pthread_cond_signal(&Ready);
    while (!Released)
        pthread_cond_wait(&Go, &Mutex);
    pthread_mutex_unlock(&Mutex);
    if (Value == &Go)
        pthread_exit(Value);
    return Value;
}

static int
TestThreads(void)
{
    pthread_t First, Second, Detached;
    pthread_mutex_t Local;
    pthread_mutexattr_t Attr;
    struct timespec Past = {1, 0};
    void *Value;
    pid_t Child;
    int Code;

    CHECK(!pthread_mutexattr_init(&Attr));
    CHECK(!pthread_mutexattr_settype(&Attr, PTHREAD_MUTEX_RECURSIVE));
    CHECK(!pthread_mutex_init(&Local, &Attr));
    CHECK(!pthread_mutex_lock(&Local) && !pthread_mutex_trylock(&Local));
    CHECK(!pthread_mutex_unlock(&Local) && !pthread_mutex_unlock(&Local));
    CHECK(!pthread_mutex_destroy(&Local));
    CHECK(!pthread_mutexattr_settype(&Attr, PTHREAD_MUTEX_ERRORCHECK));
    CHECK(!pthread_mutex_init(&Local, &Attr) && !pthread_mutexattr_destroy(&Attr));
    CHECK(!pthread_mutex_lock(&Local) && pthread_mutex_lock(&Local) == EDEADLK);
    CHECK(!pthread_mutex_unlock(&Local) && !pthread_mutex_destroy(&Local));
    CHECK(!pthread_rwlock_rdlock(&Lock) && !pthread_rwlock_tryrdlock(&Lock));
    CHECK(pthread_rwlock_trywrlock(&Lock) == EBUSY);
    CHECK(!pthread_rwlock_unlock(&Lock) && !pthread_rwlock_unlock(&Lock));
    CHECK(!pthread_rwlock_wrlock(&Lock) && pthread_rwlock_tryrdlock(&Lock) == EBUSY);
    CHECK(!pthread_rwlock_unlock(&Lock) && !pthread_rwlock_destroy(&Lock));
    CHECK(!pthread_key_create(&Key, Destroy));
    CHECK(!pthread_mutex_lock(&Mutex) && pthread_mutex_trylock(&Mutex) == EBUSY);
    CHECK(pthread_cond_timedwait(&Ready, &Mutex, &Past) == ETIMEDOUT);
    CHECK(!pthread_create(&First, NULL, Worker, &Ready));
    CHECK(!pthread_create(&Second, NULL, Worker, &Go));
    CHECK(!pthread_create(&Detached, NULL, Worker, &Mutex));
    CHECK(!pthread_detach(Detached) && !pthread_equal(First, pthread_self()));
    while (Started != 3)
        CHECK(!pthread_cond_wait(&Ready, &Mutex));
    CHECK(!pthread_setspecific(Key, &Mutex));
    Child = fork();
    CHECK(Child >= 0);
    if (!Child)
    {
        int File = open("/dev/null", O_RDWR);
        _exit(
            File >= 0 && !close(File) && pthread_getspecific(Key) == &Mutex && !setenv("FORKED", "yes", 1) &&
                    !strcmp(getenv("FORKED"), "yes") && !fflush(stdout)
                ? 0
                : 1);
    }
    CHECK(waitpid(Child, &Code, 0) == Child && WIFEXITED(Code) && !WEXITSTATUS(Code));
    CHECK(!pthread_setspecific(Key, NULL));
    Released = 1;
    CHECK(!pthread_cond_broadcast(&Go));
    while (Destroyed != 3)
        CHECK(!pthread_cond_wait(&Ready, &Mutex));
    CHECK(!pthread_mutex_unlock(&Mutex));
    CHECK(!pthread_join(First, &Value) && Value == &Ready);
    CHECK(!pthread_join(Second, &Value) && Value == &Go);
    CHECK(Initialized == 1 && !pthread_getspecific(Key) && !pthread_key_delete(Key));
    CHECK(!pthread_cond_destroy(&Ready) && !pthread_cond_destroy(&Go) && !pthread_mutex_destroy(&Mutex));
    return 0;
}

static void
Catch(int Number)
{
    sigset_t Mask;
    sigprocmask(SIG_BLOCK, NULL, &Mask);
    Caught = sigismember(&Mask, Number) && sigismember(&Mask, SIGUSR2) ? Number : -1;
    Receiver = pthread_self();
}

static void *
Suspend(void *Argument)
{
    sigset_t Empty;
    sigemptyset(&Empty);
    return sigsuspend(&Empty) == -1 && errno == EINTR ? Argument : NULL;
}

static int
TestSignals(void)
{
    struct sigaction Action = {0}, Old;
    sigset_t Mask, Pending, Empty;
    pthread_t Thread;
    void *Value;
    int Code, Number;
    pid_t Child;

    Action.sa_handler = Catch;
    CHECK(!sigemptyset(&Action.sa_mask) && !sigaddset(&Action.sa_mask, SIGUSR2));
    Action.sa_flags = SA_RESETHAND;
    CHECK(!sigaction(SIGUSR1, &Action, NULL));
    CHECK(!sigemptyset(&Empty) && !sigemptyset(&Mask) && !sigaddset(&Mask, SIGUSR1));
    CHECK(!sigprocmask(SIG_BLOCK, &Mask, NULL) && !raise(SIGUSR1));
    CHECK(!Caught && !sigpending(&Pending) && sigismember(&Pending, SIGUSR1) == 1);
    CHECK(!sigprocmask(SIG_UNBLOCK, &Mask, NULL) && Caught == SIGUSR1);
    CHECK(!sigaction(SIGUSR1, NULL, &Old) && Old.sa_handler == SIG_DFL);
    CHECK(signal(SIGUSR1, SIG_IGN) == SIG_DFL && !kill(getpid(), SIGUSR1));
    Action.sa_flags = 0;
    CHECK(!sigaction(SIGUSR1, &Action, NULL));
    CHECK(!sigprocmask(SIG_BLOCK, &Mask, NULL));
    CHECK(!pthread_create(&Thread, NULL, Suspend, &Mask));
    CHECK(!pthread_kill(Thread, SIGUSR1));
    CHECK(!pthread_join(Thread, &Value) && Value == &Mask && pthread_equal(Receiver, Thread));
    CHECK(!sigprocmask(SIG_UNBLOCK, &Mask, NULL));
    CHECK(!sigaction(SIGALRM, &Action, NULL));
    CHECK(!alarm(3) && alarm(1) > 0);
    CHECK(sigsuspend(&Empty) == -1 && errno == EINTR && Caught == SIGALRM);
    CHECK(!sigaction(SIGCHLD, &Action, NULL));
    CHECK(!sigemptyset(&Mask) && !sigaddset(&Mask, SIGCHLD));
    CHECK(!sigprocmask(SIG_BLOCK, &Mask, NULL));
    for (Number = SIGTERM;; Number = SIGKILL)
    {
        Caught = 0;
        Child = fork();
        CHECK(Child >= 0);
        if (!Child)
        {
            poll(NULL, 0, 10000);
            _exit(2);
        }
        CHECK(!kill(Child, 0) && !kill(Child, Number));
        CHECK(sigsuspend(&Empty) == -1 && errno == EINTR && Caught == SIGCHLD);
        CHECK(waitpid(Child, &Code, 0) == Child && WIFSIGNALED(Code) && WTERMSIG(Code) == Number);
        CHECK(!sigpending(&Pending) && !sigismember(&Pending, SIGCHLD));
        if (Number == SIGKILL)
            break;
    }
    CHECK(!sigprocmask(SIG_UNBLOCK, &Mask, NULL) && signal(SIGCHLD, SIG_DFL) == Catch);
    Child = fork();
    CHECK(Child >= 0);
    if (!Child)
    {
        raise(SIGTERM);
        _exit(3);
    }
    CHECK(waitpid(Child, &Code, 0) == Child && WIFSIGNALED(Code) && WTERMSIG(Code) == SIGTERM);
    return 0;
}

static int
TestIo(void)
{
    int Pair[2], Other;
    char Byte;
    static char Block[4096];
    fd_set Set;
    struct timeval Time = {0, 50000};
    struct pollfd Fds[2];
    struct termios Saved, Mode, Current;

    CHECK(!pipe(Pair));
    Fds[0] = (struct pollfd){Pair[0], POLLIN, 0};
    Fds[1] = (struct pollfd){Pair[1], POLLOUT, 0};
    CHECK(poll(Fds, 2, 0) == 1 && !Fds[0].revents && Fds[1].revents == POLLOUT);
    Other = dup(Pair[0]);
    CHECK(Other >= 0 && !fcntl(Other, F_SETFL, O_NONBLOCK));
    CHECK((fcntl(Pair[0], F_GETFL) & O_NONBLOCK) && !close(Other));
    CHECK(read(Pair[0], &Byte, 1) == -1 && errno == EAGAIN);
    FD_ZERO(&Set);
    FD_SET(Pair[0], &Set);
    CHECK(!select(Pair[0] + 1, &Set, NULL, NULL, &Time) && !FD_ISSET(Pair[0], &Set));
    CHECK(write(Pair[1], "q", 1) == 1 && poll(Fds, 1, 100) == 1 && Fds[0].revents == POLLIN);
    FD_SET(Pair[0], &Set);
    CHECK(select(Pair[0] + 1, &Set, NULL, NULL, NULL) == 1 && FD_ISSET(Pair[0], &Set));
    CHECK(read(Pair[0], &Byte, 1) == 1 && Byte == 'q');
    CHECK(!close(Pair[1]) && poll(Fds, 2, 0) == 2);
    CHECK((Fds[0].revents & POLLHUP) && Fds[1].revents == POLLNVAL && !read(Pair[0], &Byte, 1));
    CHECK(tcgetattr(Pair[0], &Saved) == -1 && errno == ENOTTY && !close(Pair[0]));
    FD_SET(Pair[0], &Set);
    CHECK(select(Pair[0] + 1, &Set, NULL, NULL, &Time) == -1 && errno == EBADF);
    CHECK(!pipe(Pair) && !fcntl(Pair[1], F_SETFL, O_NONBLOCK));
    Fds[1].fd = Pair[1];
    while (write(Pair[1], Block, sizeof(Block)) > 0)
        ;
    CHECK(errno == EAGAIN && !poll(Fds + 1, 1, 0));
    CHECK(!close(Pair[0]) && poll(Fds + 1, 1, 0) == 1 && (Fds[1].revents & POLLERR));
    CHECK(!close(Pair[1]));
    CHECK(!tcgetattr(0, &Saved));
    Mode = Saved;
    Mode.c_lflag &= ~(ICANON | ECHO);
    Mode.c_cc[VMIN] = 0;
    Mode.c_cc[VTIME] = 1;
    CHECK(!cfsetispeed(&Mode, B9600) && !cfsetospeed(&Mode, B9600));
    CHECK(!tcsetattr(0, TCSANOW, &Mode) && !tcgetattr(0, &Current));
    CHECK(Current.c_lflag == Mode.c_lflag && cfgetispeed(&Current) == B9600 && cfgetospeed(&Current) == B9600);
    CHECK(Current.c_cc[VMIN] == 0 && Current.c_cc[VTIME] == 1);
    CHECK(!tcflush(0, TCIFLUSH));
    CHECK(!read(0, &Byte, 1));
    CHECK(!fcntl(0, F_SETFL, O_NONBLOCK) && read(0, &Byte, 1) == -1 && errno == EWOULDBLOCK);
    CHECK(!fcntl(0, F_SETFL, 0));
    Other = open("/dev/tty", O_NONBLOCK | O_RDONLY);
    CHECK(Other >= 0 && isatty(Other) && read(Other, &Byte, 1) == -1 && errno == EAGAIN);
    CHECK(!close(Other) && !(fcntl(0, F_GETFL) & O_NONBLOCK));
    CHECK(!tcsetattr(0, TCSADRAIN, &Saved));
    return 0;
}

static int
TestCapture(const char *Program, char **Args, char **Env, const char *Expected, int ExitCode)
{
    char Data[64] = {0};
    int Pair[2], Code;
    posix_spawn_file_actions_t Actions;
    pid_t Child;
    ssize_t Count, Used = 0;

    CHECK(!pipe(Pair));
    CHECK(!posix_spawn_file_actions_init(&Actions));
    CHECK(!posix_spawn_file_actions_adddup2(&Actions, Pair[1], 1));
    CHECK(!posix_spawn_file_actions_addclose(&Actions, Pair[0]));
    CHECK(!posix_spawn_file_actions_addclose(&Actions, Pair[1]));
    CHECK(!posix_spawn(&Child, Program, &Actions, NULL, Args, Env));
    CHECK(!posix_spawn_file_actions_destroy(&Actions) && !close(Pair[1]));
    while ((Count = read(Pair[0], Data + Used, sizeof(Data) - Used - 1)) > 0)
        Used += Count;
    CHECK(!Count && strstr(Data, Expected) && !close(Pair[0]));
    CHECK(waitpid(Child, &Code, 0) == Child && WIFEXITED(Code) && WEXITSTATUS(Code) == ExitCode);
    return 0;
}

static int
TestNative(void)
{
    const char *Shell = "/reactos/system32/ntsh.exe";
    char *Args[] = {"ntsh.exe", "/c", "echo native-ok", NULL};
    char *LinuxArgs[] = {"linuxabi", NULL};
    char *Elf[] = {"ntelf.elf", "test value", "日本語", "", NULL};
    char *Env[] = {"NTELF_TEST=環境", "NTELF_PIPE=1", NULL};
    int Code;
    pid_t Child;

    CHECK(!TestCapture(Shell, Args, environ, "native-ok", 0));
    if (!access("linuxabi", R_OK))
        CHECK(!TestCapture("linuxabi", LinuxArgs, environ, "linuxabi passed", 0));
    if (!access("NTELF.ELF", R_OK))
        CHECK(!TestCapture("NTELF.ELF", Elf, Env, "native ELF passed", 42));
    Child = fork();
    CHECK(Child >= 0);
    if (!Child)
    {
        execl(Shell, "ntsh.exe", "/c", "exit 31", (char *)NULL);
        _exit(127);
    }
    CHECK(waitpid(Child, &Code, 0) == Child && WIFEXITED(Code) && WEXITSTATUS(Code) == 31);
    return 0;
}

int
TestRuntime(void)
{
    CHECK(!TestThreads());
    CHECK(!TestSignals());
    CHECK(!TestIo());
    CHECK(!TestNative());
    return 0;
}
