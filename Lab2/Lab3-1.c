/*
 * processes.c - แสดงสถานะและรายละเอียดของ process ทั้งหมดในระบบ Linux
 *
 * แหล่งข้อมูล (อ่านจาก /proc ซึ่งเป็น pseudo filesystem ของ kernel):
 *   /proc/<pid>/stat     -> PID, PPID, state, priority, nice, threads,
 *                           CPU time, RSS
 *   /proc/<pid>/cmdline  -> ชื่อโปรแกรมและ argument
 *   /proc/<pid>          -> เจ้าของ process (uid)
 *
 * วิธี compile:
 *   gcc -std=c11 -Wall -Wextra -O2 -o processes processes.c
 *
 * วิธีใช้:
 *   ./processes               แสดงทุก process เรียงตาม PID
 *   ./processes -n 20         แสดงแค่ 20 process แรก
 *   ./processes -s rss -r     เรียงตามหน่วยความจำจากมากไปน้อย
 *   ./processes -h            แสดงตัวเลือกทั้งหมด
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define COMM_LEN 64
#define CMD_LEN  512
#define USER_LEN 32

/* ความกว้างของทุกคอลัมน์ก่อนถึง COMMAND (รวมช่องว่างคั่น) */
#define FIXED_WIDTH 65

typedef enum {
    SORT_PID,
    SORT_PPID,
    SORT_USER,
    SORT_STATE,
    SORT_THREADS,
    SORT_PRIORITY,
    SORT_NICE,
    SORT_RSS,
    SORT_TIME,
    SORT_COMMAND
} SortKey;

typedef struct {
    int pid;
    int ppid;
    char state;                 /* R, S, D, Z, T, t, I, X, ... */
    long priority;
    long nice;
    long threads;
    unsigned long long rss_bytes;
    unsigned long long cpu_ticks;
    uid_t uid;
    char user[USER_LEN];
    char comm[COMM_LEN];
    char cmdline[CMD_LEN];
} Process;

static long page_size;
static long clock_ticks;

static SortKey g_sort = SORT_PID;
static bool g_reverse = false;

/* ------------------------------------------------------------ utilities */

static bool is_pid_name(const char *name) {
    if (name[0] == '\0') return false;
    for (const char *p = name; *p; ++p)
        if (!isdigit((unsigned char)*p)) return false;
    return true;
}

static void format_size(unsigned long long bytes, char *out, size_t size) {
    static const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
    double value = (double)bytes;
    int unit = 0;

    while (value >= 1024.0 && unit < 5) {
        value /= 1024.0;
        ++unit;
    }

    if (unit == 0)
        snprintf(out, size, "%llu B", bytes);
    else
        snprintf(out, size, "%.1f %s", value, units[unit]);
}

static void format_cpu_time(unsigned long long ticks, char *out, size_t size) {
    unsigned long long total = ticks / (unsigned long long)clock_ticks;
    unsigned long long hours = total / 3600;
    unsigned long long minutes = (total % 3600) / 60;
    unsigned long long seconds = total % 60;

    snprintf(out, size, "%llu:%02llu:%02llu", hours, minutes, seconds);
}

static void format_user(uid_t uid, char *out, size_t size) {
    static bool cached = false;
    static uid_t cached_uid;
    static char cached_name[USER_LEN];

    if (cached && uid == cached_uid) {
        snprintf(out, size, "%s", cached_name);
        return;
    }

    if (uid == (uid_t)-1) {
        snprintf(cached_name, sizeof cached_name, "-");
    } else {
        struct passwd *pw = getpwuid(uid);
        if (pw != NULL)
            snprintf(cached_name, sizeof cached_name, "%s", pw->pw_name);
        else
            snprintf(cached_name, sizeof cached_name, "%u", (unsigned)uid);
    }

    cached = true;
    cached_uid = uid;
    snprintf(out, size, "%s", cached_name);
}

static int terminal_columns(void) {
    struct winsize ws;

    if (isatty(STDOUT_FILENO) &&
        ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
        return (int)ws.ws_col;

    return 120;   /* ความกว้างเริ่มต้นเมื่อ output ไม่ได้ไปยัง terminal */
}

/* ------------------------------------------------------- อ่านข้อมูล process */

static void read_cmdline(int pid, char *out, size_t size) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/cmdline", pid);

    out[0] = '\0';

    FILE *file = fopen(path, "r");
    if (file == NULL) return;

    size_t len = fread(out, 1, size - 1, file);
    fclose(file);
    out[len] = '\0';

    /* /proc/<pid>/cmdline คั่นแต่ละ argument ด้วย '\0' */
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)out[i];
        if (c == '\0')
            out[i] = ' ';
        else if (c < 0x20 || c == 0x7f)
            out[i] = ' ';   /* กัน control character ทำให้ตารางเพี้ยน */
    }

    while (len > 0 && out[len - 1] == ' ')
        out[--len] = '\0';
}

static int read_process(int pid, Process *p) {
    char path[64];
    char buffer[1024];

    snprintf(path, sizeof path, "/proc/%d/stat", pid);

    FILE *file = fopen(path, "r");
    if (file == NULL) return -1;   /* process จบไปแล้วระหว่างที่อ่าน */

    size_t len = fread(buffer, 1, sizeof buffer - 1, file);
    fclose(file);
    buffer[len] = '\0';

    /*
     * รูปแบบ: pid (comm) state ppid ...
     * comm อาจมีช่องว่างหรือวงเล็บ จึงหาวงเล็บปิดตัวสุดท้าย
     */
    char *open = strchr(buffer, '(');
    char *close = strrchr(buffer, ')');
    if (open == NULL || close == NULL || close <= open) return -1;

    memset(p, 0, sizeof *p);
    p->pid = pid;
    p->uid = (uid_t)-1;

    size_t name_len = (size_t)(close - open - 1);
    if (name_len >= sizeof p->comm) name_len = sizeof p->comm - 1;
    memcpy(p->comm, open + 1, name_len);
    p->comm[name_len] = '\0';

    for (char *c = p->comm; *c; ++c)
        if (iscntrl((unsigned char)*c)) *c = '?';

    /*
     * แยกฟิลด์ที่เหลือด้วยช่องว่าง (มีทั้งหมดมากกว่า 22 ฟิลด์)
     * ดัชนีที่ใช้: 0=state 1=ppid 11=utime 12=stime
     *             15=priority 16=nice 17=num_threads 21=rss
     */
    char *fields[22];
    size_t field_count = 0;
    char *save = NULL;

    for (char *token = strtok_r(close + 1, " \t\n", &save);
         token != NULL && field_count < 22;
         token = strtok_r(NULL, " \t\n", &save))
        fields[field_count++] = token;

    if (field_count < 22) return -1;

    unsigned long utime = strtoul(fields[11], NULL, 10);
    unsigned long stime = strtoul(fields[12], NULL, 10);
    long rss = strtol(fields[21], NULL, 10);

    p->state = fields[0][0];
    p->ppid = (int)strtol(fields[1], NULL, 10);
    p->priority = strtol(fields[15], NULL, 10);
    p->nice = strtol(fields[16], NULL, 10);
    p->threads = strtol(fields[17], NULL, 10);
    p->cpu_ticks = (unsigned long long)utime + (unsigned long long)stime;
    if (rss < 0) rss = 0;
    p->rss_bytes = (unsigned long long)rss * (unsigned long long)page_size;

    /* เจ้าของ process คือ uid ของ directory /proc/<pid> */
    snprintf(path, sizeof path, "/proc/%d", pid);
    struct stat st;
    if (stat(path, &st) == 0)
        p->uid = st.st_uid;

    format_user(p->uid, p->user, sizeof p->user);

    read_cmdline(pid, p->cmdline, sizeof p->cmdline);
    if (p->cmdline[0] == '\0') {
        /* kernel thread ไม่มี cmdline ให้แสดงชื่อในวงเล็บแทน */
        snprintf(p->cmdline, sizeof p->cmdline, "[%s]", p->comm);
    }

    return 0;
}

static Process *collect_processes(size_t *count_out) {
    DIR *dir = opendir("/proc");
    if (dir == NULL) {
        perror("opendir /proc");
        return NULL;
    }

    Process *list = NULL;
    size_t count = 0;
    size_t capacity = 0;

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (!is_pid_name(entry->d_name)) continue;

        Process process;
        if (read_process(atoi(entry->d_name), &process) != 0) continue;

        if (count == capacity) {
            size_t new_capacity = capacity == 0 ? 256 : capacity * 2;
            Process *grown = realloc(list, new_capacity * sizeof *list);
            if (grown == NULL) {
                perror("realloc");
                free(list);
                closedir(dir);
                return NULL;
            }
            list = grown;
            capacity = new_capacity;
        }

        list[count++] = process;
    }

    closedir(dir);
    *count_out = count;
    return list;
}

/* --------------------------------------------------------------- sorting */

static int compare_ull(unsigned long long a, unsigned long long b) {
    return (a > b) - (a < b);
}

static int compare_process(const void *left, const void *right) {
    const Process *a = left;
    const Process *b = right;
    int result = 0;

    switch (g_sort) {
        case SORT_PID:      result = (a->pid > b->pid) - (a->pid < b->pid); break;
        case SORT_PPID:     result = (a->ppid > b->ppid) - (a->ppid < b->ppid); break;
        case SORT_USER:     result = strcasecmp(a->user, b->user); break;
        case SORT_STATE:    result = (a->state > b->state) - (a->state < b->state); break;
        case SORT_THREADS:  result = (a->threads > b->threads) - (a->threads < b->threads); break;
        case SORT_PRIORITY: result = (a->priority > b->priority) - (a->priority < b->priority); break;
        case SORT_NICE:     result = (a->nice > b->nice) - (a->nice < b->nice); break;
        case SORT_RSS:      result = compare_ull(a->rss_bytes, b->rss_bytes); break;
        case SORT_TIME:     result = compare_ull(a->cpu_ticks, b->cpu_ticks); break;
        case SORT_COMMAND:  result = strcasecmp(a->cmdline, b->cmdline); break;
    }

    if (result == 0)
        result = (a->pid > b->pid) - (a->pid < b->pid);

    return g_reverse ? -result : result;
}

/* --------------------------------------------------------------- display */

static void print_command(const char *command, int width) {
    int len = (int)strlen(command);

    if (len <= width) {
        fputs(command, stdout);
        return;
    }

    int keep = width - 3;   /* เผื่อที่ให้ "..." */
    if (keep < 1) keep = 1;

    /* ไม่ตัดกลางตัวอักษร UTF-8 */
    while (keep > 0 && ((unsigned char)command[keep] & 0xC0) == 0x80)
        --keep;

    fwrite(command, 1, (size_t)keep, stdout);
    fputs("...", stdout);
}

static void print_table(const Process *list, size_t count) {
    int command_width = terminal_columns() - FIXED_WIDTH;
    if (command_width < 16) command_width = 16;

    printf("%7s %6s %-9s %-4s %4s %4s %3s %10s %9s %s\n",
           "PID", "PPID", "USER", "STAT", "THR", "PRI", "NI",
           "RSS", "TIME", "COMMAND");

    for (int i = 0; i < FIXED_WIDTH + command_width; ++i)
        putchar('-');
    putchar('\n');

    for (size_t i = 0; i < count; ++i) {
        const Process *p = &list[i];
        char rss[32];
        char cpu_time[32];

        format_size(p->rss_bytes, rss, sizeof rss);
        format_cpu_time(p->cpu_ticks, cpu_time, sizeof cpu_time);

        printf("%7d %6d %-9s %-4c %4ld %4ld %3ld %10s %9s ",
               p->pid, p->ppid, p->user, p->state,
               p->threads, p->priority, p->nice, rss, cpu_time);

        print_command(p->cmdline, command_width);
        putchar('\n');
    }
}

static void print_summary(const Process *list, size_t total, size_t shown) {
    size_t counts[256] = {0};

    for (size_t i = 0; i < total; ++i)
        counts[(unsigned char)list[i].state]++;

    printf("\nStates: R=Running  S=Sleeping  D=Disk sleep  Z=Zombie\n"
           "        T=Stopped  t=Tracing stop  I=Idle  X=Dead\n");

    printf("Total: %zu process%s", total, total == 1 ? "" : "es");
    if (shown < total)
        printf(" (showing %zu)", shown);
    putchar('\n');

    printf("Counts:");
    bool any = false;
    const char *order = "RSDZTtIWX";
    for (const char *c = order; *c; ++c) {
        if (counts[(unsigned char)*c] == 0) continue;
        printf(" %c=%zu", *c, counts[(unsigned char)*c]);
        any = true;
    }
    if (!any) printf(" -");
    putchar('\n');
}

/* ------------------------------------------------------------------ main */

static void usage(const char *program) {
    printf("Usage: %s [options]\n\n", program);
    printf("Options:\n");
    printf("  -n N       show at most N processes\n");
    printf("  -s FIELD   sort by: pid, ppid, user, state, threads,\n");
    printf("                      priority, nice, rss, time, command\n");
    printf("  -r         reverse sort order\n");
    printf("  -h         show this help\n\n");
    printf("Examples:\n");
    printf("  %s                 list every process by PID\n", program);
    printf("  %s -s rss -r       biggest memory users first\n", program);
    printf("  %s -n 20 -s time   top 20 by CPU time\n", program);
}

static bool set_sort_key(const char *name) {
    static const struct {
        const char *name;
        SortKey key;
    } fields[] = {
        {"pid", SORT_PID},
        {"ppid", SORT_PPID},
        {"user", SORT_USER},
        {"state", SORT_STATE},
        {"threads", SORT_THREADS},
        {"priority", SORT_PRIORITY},
        {"nice", SORT_NICE},
        {"rss", SORT_RSS},
        {"mem", SORT_RSS},
        {"memory", SORT_RSS},
        {"time", SORT_TIME},
        {"cpu", SORT_TIME},
        {"command", SORT_COMMAND},
        {"cmd", SORT_COMMAND},
        {"name", SORT_COMMAND},
    };

    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i) {
        if (strcasecmp(name, fields[i].name) == 0) {
            g_sort = fields[i].key;
            return true;
        }
    }
    return false;
}

int main(int argc, char **argv) {
    size_t limit = 0;
    int option;

    while ((option = getopt(argc, argv, "n:s:rh")) != -1) {
        switch (option) {
            case 'n': {
                char *end = NULL;
                long value = strtol(optarg, &end, 10);
                if (optarg[0] == '\0' || end == NULL || *end != '\0' || value <= 0) {
                    fprintf(stderr, "%s: invalid process count '%s'\n",
                            argv[0], optarg);
                    return 2;
                }
                limit = (size_t)value;
                break;
            }
            case 's':
                if (!set_sort_key(optarg)) {
                    fprintf(stderr, "%s: unknown sort field '%s'\n",
                            argv[0], optarg);
                    return 2;
                }
                break;
            case 'r':
                g_reverse = true;
                break;
            case 'h':
                usage(argv[0]);
                return 0;
            default:
                usage(argv[0]);
                return 2;
        }
    }

    if (optind < argc) {
        fprintf(stderr, "%s: unexpected argument '%s'\n", argv[0], argv[optind]);
        return 2;
    }

    page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) page_size = 4096;

    clock_ticks = sysconf(_SC_CLK_TCK);
    if (clock_ticks <= 0) clock_ticks = 100;

    size_t total = 0;
    Process *list = collect_processes(&total);
    if (list == NULL) return 1;

    if (total == 0) {
        printf("No processes found.\n");
        free(list);
        return 0;
    }

    qsort(list, total, sizeof *list, compare_process);

    size_t shown = (limit > 0 && limit < total) ? limit : total;

    print_table(list, shown);
    print_summary(list, total, shown);

    free(list);
    return 0;
}
