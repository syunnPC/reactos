/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     POSIX client integration tests
 */

#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int TestRuntime(void);

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s (errno %d)\n", \
                                                __LINE__, #expr, errno); return 1; } } while (0)

static int
TestFiles(void)
{
    const char *Name = "日本語.txt";
    struct stat Info;
    int File, Other, Found = 0;
    DIR *Directory;
    struct dirent *Entry;
    char Data[8], *Path;
    FILE *Stream;
    mode_t Mask = umask(0222);

    File = open("masked", O_CREAT | O_EXCL | O_RDWR, 0666);
    CHECK(File >= 0 && !close(File) && umask(Mask) == 0222);
    CHECK(!stat("masked", &Info) && !(Info.st_mode & 0222));
    CHECK(!chmod("masked", 0600) && !unlink("masked"));
    CHECK(mkdir("作業", 0700) == 0);
    CHECK(chdir("作業") == 0);
    Path = getcwd(NULL, 0);
    CHECK(Path && strstr(Path, "/作業"));
    free(Path);
    CHECK(open(Name, O_RDONLY) == -1 && errno == ENOENT);
    CHECK(open("\xc0\x80", O_RDONLY) == -1 && errno == EILSEQ);
    File = open(Name, O_CREAT | O_EXCL | O_RDWR, 0600);
    CHECK(File >= 3);
    CHECK(open(Name, O_CREAT | O_EXCL | O_RDWR, 0600) == -1 && errno == EEXIST);
    Other = dup(File);
    CHECK(Other > File);
    CHECK(write(File, "abc", 3) == 3);
    CHECK(lseek(Other, 0, SEEK_CUR) == 3);
    CHECK(lseek(File, -2, SEEK_END) == 1);
    CHECK(read(Other, Data, sizeof(Data)) == 2 && !memcmp(Data, "bc", 2));
    CHECK(fstat(File, &Info) == 0 && S_ISREG(Info.st_mode) && Info.st_size == 3);
    CHECK(ftruncate(Other, 5) == 0 && lseek(File, 0, SEEK_END) == 5);
    CHECK(ftruncate(File, 3) == 0);
    CHECK(!fchmod(File, 0444) && !fstat(File, &Info) && !(Info.st_mode & 0222));
    CHECK(!chmod(Name, 0644) && !lstat(Name, &Info) && (Info.st_mode & S_IWUSR));
    Path = realpath(Name, NULL);
    CHECK(Path && strstr(Path, "/作業/日本語.txt"));
    free(Path);
    if (!symlink(Name, "link"))
    {
        char Target[64];
        CHECK(!lstat("link", &Info) && S_ISLNK(Info.st_mode));
        CHECK(readlink("link", Target, sizeof(Target)) == (ssize_t)strlen(Name));
        CHECK(!memcmp(Target, Name, strlen(Name)) && !unlink("link"));
    }
    else
    {
        CHECK(errno == ENOTSUP || errno == EPERM || errno == EACCES);
        CHECK(lstat("link", &Info) == -1 && errno == ENOENT);
    }
    CHECK(close(Other) == 0 && close(File) == 0);
    CHECK(close(File) == -1 && errno == EBADF);
    Stream = fopen(Name, "a");
    CHECK(Stream && fprintf(Stream, "%d\n", 42) == 3 && fclose(Stream) == 0);
    CHECK(stat(Name, &Info) == 0 && Info.st_size == 6);
    Stream = fopen(Name, "r");
    CHECK(Stream && fgets(Data, sizeof(Data), Stream) && !strcmp(Data, "abc42\n"));
    CHECK(fclose(Stream) == 0);
    Directory = opendir(".");
    CHECK(Directory);
    errno = 0;
    while ((Entry = readdir(Directory)))
        Found += !strcmp(Entry->d_name, Name);
    CHECK(!errno && Found == 1 && closedir(Directory) == 0);
    CHECK(stat("日本語.txt/", &Info) == -1 && errno == ENOTDIR);
    CHECK(rename(Name, "new") == 0 && unlink("new") == 0);
    File = open("/dev/null", O_RDWR);
    CHECK(File >= 0 && write(File, "abc", 3) == 3 && !read(File, Data, 1));
    CHECK(fstat(File, &Info) == 0 && S_ISCHR(Info.st_mode) && close(File) == 0);
    CHECK(stat("/dev/null", &Info) == 0 && S_ISCHR(Info.st_mode));
    CHECK(chdir("..") == 0 && rmdir("作業") == 0);
    return 0;
}

static int
TestProcess(const char *Image)
{
    int Fds[2], Code, File;
    posix_spawn_file_actions_t Actions;
    pid_t Child, Parent = getpid();
    char Buf[12];
    const char *Program = strrchr(Image, '/');
    char *Args[] = {"worker", "with space", "", "日本語", "a\"b\\", NULL};
    char *Env[] = {"CHECK=引数", NULL};

    Program = Program ? Program + 1 : Image;
    CHECK(pipe(Fds) == 0);
    CHECK(lseek(Fds[0], 0, SEEK_SET) == -1 && errno == ESPIPE);
    File = open("result", O_CREAT | O_TRUNC | O_RDWR, 0600);
    CHECK(File >= 0 && dup2(File, 9) == 9 && dup2(File, 10) == 10);
    CHECK(fcntl(10, F_SETFD, FD_CLOEXEC) == 0);
    Child = fork();
    CHECK(Child >= 0);
    if (!Child)
    {
        CHECK(getppid() == Parent && getpid() != Parent);
        CHECK(close(Fds[0]) == 0 && dup2(Fds[1], 1) == 1 && close(Fds[1]) == 0);
        CHECK(fcntl(10, F_GETFD) == FD_CLOEXEC);
        CHECK(execve("missing", Args, Env) == -1 && errno == ENOENT);
        execve(Image, Args, Env);
        perror("execve");
        _exit(127);
    }
    CHECK(close(Fds[1]) == 0 && close(9) == 0 && close(10) == 0);
    CHECK(read(Fds[0], Buf, sizeof(Buf)) == 4 && !memcmp(Buf, "pipe", 4));
    CHECK(read(Fds[0], Buf, sizeof(Buf)) == 0 && close(Fds[0]) == 0);
    CHECK(waitpid(Child, &Code, 0) == Child && WIFEXITED(Code) && WEXITSTATUS(Code) == 37);
    CHECK(waitpid(Child, NULL, WNOHANG) == -1 && errno == ECHILD);
    CHECK(lseek(File, 0, SEEK_CUR) == 4 && close(File) == 0);

    Args[0] = "spawned";
    CHECK(posix_spawn(&Child, Image, NULL, NULL, Args, Env) == 0);
    CHECK(wait(&Code) == Child && WIFEXITED(Code) && WEXITSTATUS(Code) == 23);
    CHECK(setenv("PATH", ".", 1) == 0);
    CHECK(posix_spawn_file_actions_init(&Actions) == 0);
    CHECK(posix_spawn_file_actions_addopen(&Actions, 8, "action", O_CREAT | O_TRUNC | O_WRONLY, 0600) == 0);
    CHECK(posix_spawn_file_actions_adddup2(&Actions, 8, 1) == 0);
    CHECK(posix_spawn_file_actions_addclose(&Actions, 8) == 0);
    Args[0] = "redirect";
    CHECK(posix_spawnp(&Child, Program, &Actions, NULL, Args, Env) == 0);
    CHECK(posix_spawn_file_actions_destroy(&Actions) == 0);
    CHECK(waitpid(Child, &Code, 0) == Child && WEXITSTATUS(Code) == 24);
    File = open("action", O_RDONLY);
    CHECK(File >= 0 && read(File, Buf, sizeof(Buf)) == 6 && !memcmp(Buf, "action", 6));
    CHECK(close(File) == 0 && unlink("action") == 0);
    Child = fork();
    CHECK(Child >= 0);
    if (!Child)
    {
        Args[0] = "spawned";
        CHECK(posix_spawn(&Child, Image, NULL, NULL, Args, Env) == 0);
        CHECK(snprintf(Buf, sizeof(Buf), "%d", Child) > 0);
        CHECK(setenv("CHILD", Buf, 1) == 0);
        CHECK(snprintf(Buf, sizeof(Buf), "%d", getpid()) > 0);
        execlp(Program, "search", "with space", "", "日本語", Buf, (char *)NULL);
        _exit(127);
    }
    CHECK(waitpid(Child, &Code, 0) == Child && WEXITSTATUS(Code) == 25);
    CHECK(unsetenv("PATH") == 0 && !getenv("PATH"));
    CHECK(pipe(Fds) == 0);
    Child = fork();
    CHECK(Child >= 0);
    if (!Child)
    {
        close(Fds[1]);
        _exit(read(Fds[0], Buf, 1) == 1 ? 41 : 42);
    }
    CHECK(waitpid(-1, NULL, WNOHANG) == 0);
    CHECK(write(Fds[1], "x", 1) == 1 && close(Fds[1]) == 0 && close(Fds[0]) == 0);
    CHECK(waitpid(-1, &Code, 0) == Child && WEXITSTATUS(Code) == 41);
    return 0;
}

int
main(int argc, char **argv, char **envp)
{
    CHECK(argc == 5 && !argv[argc] && envp && *envp);
    CHECK(!strcmp(argv[1], "with space") && !*argv[2] && !strcmp(argv[3], "日本語"));
    CHECK(getenv("CHECK") && !strcmp(getenv("CHECK"), "引数"));
    if (!strcmp(argv[0], "search"))
    {
        int Code;
        pid_t Child;
        CHECK(getenv("PATH") && !strcmp(getenv("PATH"), "."));
        CHECK(getpid() == atoi(argv[4]) && getenv("CHILD"));
        Child = atoi(getenv("CHILD"));
        CHECK(waitpid(Child, &Code, 0) == Child && WEXITSTATUS(Code) == 23);
        return 25;
    }
    if (!strcmp(argv[0], "redirect"))
    {
        CHECK(fcntl(8, F_GETFD) == -1 && errno == EBADF);
        CHECK(printf("action") == 6);
        return 24;
    }
    if (!strcmp(argv[0], "worker") || !strcmp(argv[0], "spawned"))
    {
        CHECK(!strcmp(argv[4], "a\"b\\") && !envp[1]);
        if (!strcmp(argv[0], "spawned"))
            return 23;
        CHECK(fcntl(10, F_GETFD) == -1 && errno == EBADF);
        CHECK(write(9, "data", 4) == 4);
        CHECK(write(1, "pipe", 4) == 4);
        return 37;
    }
    CHECK(access(argv[0], R_OK) == 0);
    CHECK(getuid() == geteuid() && getgid() == getegid());
    CHECK(TestFiles() == 0);
    CHECK(access("", F_OK) == -1 && errno == ENOENT);
    CHECK(TestProcess(argv[4]) == 0);
    CHECK(!TestRuntime());
    puts("POSIX passed");
    return 0;
}
