/* Standalone POSIX C23 PoE UART tool for JG926A (Nuvoton M0516LDE1).
 * Zero external dependencies beyond libc (builds cleanly static on MIPS-BE 4KEc musl).
 *
 * Subcommands:
 *   dry-run <image.bin>
 *   probe   [--port /dev/ttyS1] [--patch]
 *   diag    [--port /dev/ttyS1] [--burst 50]
 *   dump       --port <dev> --addr <hex> --len <bytes> --out <file>
 *   reset-chip [--port /dev/ttyS1] --mask <hex>
 *   flash      <image.bin> --port <dev> --i-understand-this-erases-aprom
 *           [--already-in-ldrom] [--verify-patch]
 *           [--chunk-delay-ms 100] [--step-scale-pct 100]
 *   b64dec  <outfile>
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define APROM_SIZE     40960u
#define IAP_CHUNK_SIZE 60u

/* --- CRC-16/BUYPASS (poly 0x8005, init 0x0000, no reflect, no xorout) --- */
static uint16_t crc16_buypass(const uint8_t *data, size_t len)
{
    uint16_t crc = 0u;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x8005u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

/* --- Minimal SHA-256 (FIPS 180-4) --- */
typedef struct {
    uint32_t h[8];
    uint64_t total_len;
    uint8_t buf[64];
    size_t buf_len;
} sha256_ctx_t;

static const uint32_t SHA256_K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

static void sha256_init(sha256_ctx_t *c)
{
    c->h[0] = 0x6a09e667u; c->h[1] = 0xbb67ae85u; c->h[2] = 0x3c6ef372u; c->h[3] = 0xa54ff53au;
    c->h[4] = 0x510e527fu; c->h[5] = 0x9b05688cu; c->h[6] = 0x1f83d9abu; c->h[7] = 0x5be0cd19u;
    c->total_len = 0u;
    c->buf_len = 0u;
}

static void sha256_compress(sha256_ctx_t *c, const uint8_t b[64])
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)b[i * 4] << 24) | ((uint32_t)b[i * 4 + 1] << 16) |
               ((uint32_t)b[i * 4 + 2] << 8) | (uint32_t)b[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], bb = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + SHA256_K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & bb) ^ (a & cc) ^ (bb & cc);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = bb; bb = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += bb; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void sha256_update(sha256_ctx_t *c, const uint8_t *data, size_t len)
{
    c->total_len += len;
    while (len > 0) {
        size_t take = 64u - c->buf_len;
        if (take > len) take = len;
        memcpy(c->buf + c->buf_len, data, take);
        c->buf_len += take;
        data += take;
        len -= take;
        if (c->buf_len == 64u) {
            sha256_compress(c, c->buf);
            c->buf_len = 0u;
        }
    }
}

static void sha256_final(sha256_ctx_t *c, uint8_t out[32])
{
    uint64_t bits = c->total_len * 8u;
    uint8_t pad = 0x80u;
    sha256_update(c, &pad, 1);
    pad = 0u;
    while (c->buf_len != 56u) {
        sha256_update(c, &pad, 1);
    }
    uint8_t lenbe[8];
    for (int i = 0; i < 8; i++) {
        lenbe[i] = (uint8_t)(bits >> (56 - i * 8));
    }
    sha256_update(c, lenbe, 8);
    for (int i = 0; i < 8; i++) {
        out[i * 4]     = (uint8_t)(c->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(c->h[i]);
    }
}

static void sha256_hex(const uint8_t *data, size_t len, char out[65])
{
    static const char hx[] = "0123456789abcdef";
    sha256_ctx_t ctx;
    uint8_t dig[32];
    sha256_init(&ctx);
    sha256_update(&ctx, data, len);
    sha256_final(&ctx, dig);
    for (int i = 0; i < 32; i++) {
        out[i * 2]     = hx[(dig[i] >> 4) & 0xFu];
        out[i * 2 + 1] = hx[dig[i] & 0xFu];
    }
    out[64] = '\0';
}

/* --- Helpers --- */
static void msleep(uint32_t ms)
{
    if (ms > 0) {
        usleep((useconds_t)ms * 1000u);
    }
}

static uint8_t frame_csum(const uint8_t f[11])
{
    uint32_t s = 0;
    for (int i = 0; i < 11; i++) s += f[i];
    return (uint8_t)(s & 0xFFu);
}

static void make_frame(uint8_t out[12], uint8_t cmd, uint8_t seq, const uint8_t *args, size_t nargs)
{
    memset(out, 0xFF, 11);
    out[0] = cmd;
    out[1] = seq;
    if (args && nargs > 0) {
        if (nargs > 9) nargs = 9;
        memcpy(out + 2, args, nargs);
    }
    out[11] = frame_csum(out);
}

static void print_hex(const char *label, const uint8_t *buf, size_t n)
{
    if (label) printf("%s: ", label);
    for (size_t i = 0; i < n; i++) {
        printf("%s%02x", (i ? " " : ""), buf[i]);
    }
    printf("\n");
}

static int check_proc_port_holders(int fd, const char *port)
{
    /* Skip PTY slave paths (/dev/pts/N, /dev/ttysN) where a test harness legitimately holds master/slave */
    if (strncmp(port, "/dev/pts/", 9) == 0 || strncmp(port, "/dev/ttys", 9) == 0) {
        return 0;
    }
    struct stat target_st;
    if (fstat(fd, &target_st) != 0) {
        return 0;
    }
    DIR *proc_dir = opendir("/proc");
    if (!proc_dir) {
        return 0;
    }
    const pid_t self_pid = getpid();
    struct dirent *pde;
    while ((pde = readdir(proc_dir)) != nullptr) {
        char *endp = nullptr;
        long pid = strtol(pde->d_name, &endp, 10);
        if (pid <= 0 || !endp || *endp != '\0' || (pid_t)pid == self_pid) {
            continue;
        }
        char fd_dir_path[128];
        snprintf(fd_dir_path, sizeof(fd_dir_path), "/proc/%ld/fd", pid);
        DIR *fd_dir = opendir(fd_dir_path);
        if (!fd_dir) {
            continue;
        }
        struct dirent *fde;
        while ((fde = readdir(fd_dir)) != nullptr) {
            if (fde->d_name[0] == '.') continue;
            char link_path[512];
            snprintf(link_path, sizeof(link_path), "/proc/%ld/fd/%s", pid, fde->d_name);
            struct stat st;
            if (stat(link_path, &st) == 0 &&
                st.st_dev == target_st.st_dev &&
                st.st_ino == target_st.st_ino) {
                closedir(fd_dir);
                closedir(proc_dir);
                fprintf(stderr, "ERROR: %s is already open by PID %ld (stop /etc/init.d/poe first)\n",
                        port, pid);
                return -1;
            }
        }
        closedir(fd_dir);
    }
    closedir(proc_dir);
    return 0;
}

static int open_serial_19200(const char *port)
{
    int fd = open(port, O_RDWR | O_NOCTTY);
    if (fd < 0) {
        fprintf(stderr, "ERROR: open(%s): %s\n", port, strerror(errno));
        return -1;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        fprintf(stderr, "ERROR: %s is locked by another process (%s; stop /etc/init.d/poe first)\n",
                port, strerror(errno));
        close(fd);
        return -1;
    }
    if (check_proc_port_holders(fd, port) != 0) {
        close(fd);
        return -1;
    }
    struct termios tio;
    if (tcgetattr(fd, &tio) != 0) {
        fprintf(stderr, "ERROR: tcgetattr(%s): %s\n", port, strerror(errno));
        close(fd);
        return -1;
    }
    cfmakeraw(&tio);
    tio.c_cflag = (tio.c_cflag & ~CSIZE) | CS8 | CLOCAL | CREAD;
    tio.c_cflag &= ~(PARENB | CSTOPB | CRTSCTS);
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;
    if (cfsetispeed(&tio, B19200) != 0 || cfsetospeed(&tio, B19200) != 0) {
        fprintf(stderr, "ERROR: cfsetspeed B19200 failed\n");
        close(fd);
        return -1;
    }
    if (tcsetattr(fd, TCSANOW, &tio) != 0) {
        fprintf(stderr, "ERROR: tcsetattr(%s): %s\n", port, strerror(errno));
        close(fd);
        return -1;
    }
    tcflush(fd, TCIOFLUSH);
    return fd;
}

static int write_all(int fd, const uint8_t *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            fprintf(stderr, "ERROR: write: %s\n", strerror(errno));
            return -1;
        }
        off += (size_t)n;
    }
    tcdrain(fd);
    return 0;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000u);
}

static ssize_t read_exact_timeout(int fd, uint8_t *buf, size_t want, uint32_t timeout_ms)
{
    size_t got = 0;
    uint64_t deadline = now_ms() + timeout_ms;
    while (got < want) {
        uint64_t t = now_ms();
        if (t >= deadline) break;
        uint64_t rem = deadline - t;
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        struct timeval tv;
        tv.tv_sec = (time_t)(rem / 1000u);
        tv.tv_usec = (suseconds_t)((rem % 1000u) * 1000u);
        int rv = select(fd + 1, &rfds, nullptr, nullptr, &tv);
        if (rv < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (rv == 0) {
            break;
        }
        ssize_t n = read(fd, buf + got, want - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;
        got += (size_t)n;
    }
    return (ssize_t)got;
}

static int send_and_recv(int fd, const uint8_t tx[12], uint8_t rx[12], uint32_t timeout_ms)
{
    tcflush(fd, TCIFLUSH);
    if (write_all(fd, tx, 12) != 0) return -1;
    ssize_t n = read_exact_timeout(fd, rx, 12, timeout_ms);
    if (n != 12) return 0;
    if (frame_csum(rx) != rx[11]) return -2;
    return 1;
}

static int load_and_verify_aprom(const char *path, uint8_t out[APROM_SIZE], uint16_t *crc_out, char sha_out[65])
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "ERROR: cannot open %s: %s\n", path, strerror(errno));
        return -1;
    }
    size_t n = fread(out, 1, APROM_SIZE, fp);
    int extra = fgetc(fp);
    fclose(fp);
    if (n != APROM_SIZE || extra != EOF) {
        fprintf(stderr, "ERROR: %s size invalid (got %zu, expected %u)\n", path, n, APROM_SIZE);
        return -1;
    }
    uint16_t stored = (uint16_t)(((uint16_t)out[APROM_SIZE - 2] << 8) | out[APROM_SIZE - 1]);
    uint16_t calc = crc16_buypass(out, APROM_SIZE - 2);
    if (stored != calc) {
        fprintf(stderr, "ERROR: CRC-16/BUYPASS mismatch: stored=0x%04x calc=0x%04x\n", stored, calc);
        return -1;
    }
    *crc_out = calc;
    sha256_hex(out, APROM_SIZE, sha_out);
    return 0;
}

static int cmd_dry_run(const char *path)
{
    uint8_t img[APROM_SIZE];
    uint16_t crc = 0;
    char sha[65];
    if (load_and_verify_aprom(path, img, &crc, sha) != 0) return 1;
    size_t chunks = (APROM_SIZE + IAP_CHUNK_SIZE - 1u) / IAP_CHUNK_SIZE;
    size_t last_off = (chunks - 1u) * IAP_CHUNK_SIZE;
    size_t last_len = APROM_SIZE - last_off;
    uint8_t f_clr_cfg[12], f_clr_img[12], f_poll[12];
    uint8_t aa = 0xAAu, z = 0x00u;
    make_frame(f_clr_cfg, 0xE0u, 0xE0u, &aa, 1);
    make_frame(f_clr_img, 0xE0u, 0xC0u, &aa, 1);
    make_frame(f_poll,    0x20u, 0x00u, &z,  1);
    printf("Image          : %s (%u B)\n", path, APROM_SIZE);
    printf("CRC-16/BUYPASS : 0x%04x (VALID)\n", crc);
    printf("SHA-256        : %s\n", sha);
    print_hex("Clear config   ", f_clr_cfg, 12);
    print_hex("Clear image    ", f_clr_img, 12);
    print_hex("Status poll    ", f_poll, 12);
    printf("Stream chunks  : %zu x (4B hdr + up to %uB data) = %zu B wire\n",
           chunks, IAP_CHUNK_SIZE, chunks * 4u + APROM_SIZE);
    printf("First hdr      : e0 80 00 00\n");
    printf("Last hdr/len   : e0 80 %02x %02x (%zu B data)\n",
           (unsigned)((last_off >> 8) & 0xFFu), (unsigned)(last_off & 0xFFu), last_len);
    printf("Commit frame   : e0 40\n");
    printf("DRY-RUN OK: no serial port opened, nothing written.\n");
    return 0;
}

static int cmd_probe(int argc, char **argv)
{
    const char *port = "/dev/ttyS1";
    int patch = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) port = argv[++i];
        else if (strcmp(argv[i], "--patch") == 0) patch = 1;
        else { fprintf(stderr, "Unknown probe arg: %s\n", argv[i]); return 1; }
    }
    int fd = open_serial_19200(port);
    if (fd < 0) return 1;
    uint8_t tx[12], rx[12], z = 0u;
    int rc = 0;

    make_frame(tx, 0x20u, 0x01u, &z, 1);
    int r = send_and_recv(fd, tx, rx, 1000u);
    if (r != 1 || rx[0] != 0x20u) {
        fprintf(stderr, "ERROR: 0x20 probe failed (r=%d)\n", r);
        close(fd);
        return 1;
    }
    print_hex("0x20 reply", rx, 12);
    printf("  fw=v%u.%u dev_id=0x%02x%02x ports=%u\n", rx[7], rx[10], rx[5], rx[6], rx[3]);

    make_frame(tx, 0x55u, 0x02u, &z, 1);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r == 1 && rx[0] == 0x55u) {
        print_hex("0x55 reply", rx, 12);
        printf("  pdid=0x%02x%02x%02x%02x\n", rx[3], rx[4], rx[5], rx[6]);
    } else {
        printf("0x55 reply: none/invalid (r=%d)\n", r);
    }

    make_frame(tx, 0x23u, 0x05u, &z, 1);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r == 1 && rx[0] == 0x23u) {
        print_hex("0x23 reply", rx, 12);
        printf("  sys_pwr_limit_mode=%u\n", rx[7]);
    } else {
        printf("0x23 reply: none/invalid (r=%d)\n", r);
    }

    make_frame(tx, 0x30u, 0x06u, &z, 1);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r == 1 && rx[0] == 0x30u) {
        print_hex("0x30 reply", rx, 12);
        printf("  port0: V=%.1fV I=%umA T=%dC P=%.1fW\n",
               ((rx[3] << 8) | rx[4]) / 10.0, (unsigned)((rx[5] << 8) | rx[6]),
               (int)(int16_t)(((uint16_t)rx[7] << 8) | rx[8]), ((rx[9] << 8) | rx[10]) / 10.0);
    } else {
        printf("0x30 reply: none/invalid (r=%d)\n", r);
    }

    if (patch) {
        int is_track_a = 0, is_track_b = 0;
        make_frame(tx, 0x61u, 0x03u, nullptr, 0);
        r = send_and_recv(fd, tx, rx, 2000u);
        if (r == 1 && rx[0] == 0x61u && rx[2] == 0u && rx[7] == 1u) {
            if (rx[8] == 'P' && rx[9] == '2') is_track_a = 1;
            else if (rx[8] == 'C' && rx[9] == 'R') is_track_b = 1;
        }
        if (!is_track_a && !is_track_b) {
            fprintf(stderr, "ERROR: 0x61 probe failed (r=%d)\n", r);
            if (r == 1) print_hex("0x61 reply", rx, 12);
            rc = 5;
        } else {
            print_hex("0x61 reply", rx, 12);
            printf("  calc=0x%02x%02x stored=0x%02x%02x match=%u tag=%c%c.%u (%s)\n",
                   rx[3], rx[4], rx[5], rx[6], rx[7], rx[8], rx[9], rx[10],
                   is_track_a ? "Track A" : "Track B");
        }

        make_frame(tx, 0x63u, 0x04u, nullptr, 0);
        r = send_and_recv(fd, tx, rx, 1000u);
        if (is_track_b) {
            if (r != 1 || rx[0] != 0x63u || rx[2] != 0u || rx[10] < 1u || rx[10] > 12u) {
                fprintf(stderr, "ERROR: 0x63 Track B probe failed (r=%d)\n", r);
                if (r == 1) print_hex("0x63 reply", rx, 12);
                rc = 6;
            } else {
                uint32_t up = ((uint32_t)rx[3] << 24) | ((uint32_t)rx[4] << 16) |
                              ((uint32_t)rx[5] << 8)  |  (uint32_t)rx[6];
                print_hex("0x63 reply", rx, 12);
                printf("  uptime=%ums i2c_err=%u bcm_reload=%u flags=0x%02x chips=%u\n",
                       up, rx[7], rx[8], rx[9], rx[10]);
            }
        } else {
            if (r != 1 || rx[0] != 0x63u || rx[2] != 0u || rx[10] != 'A') {
                fprintf(stderr, "ERROR: 0x63 probe failed (r=%d)\n", r);
                if (r == 1) print_hex("0x63 reply", rx, 12);
                rc = 6;
            } else {
                print_hex("0x63 reply", rx, 12);
                printf("  chips=%u ports=%u dirty=%u mode=0x%02x bank=%u limit=%u p2=0x%02x marker=%c\n",
                       rx[3], rx[4], rx[5], rx[6], rx[7], rx[8], rx[9], rx[10]);
            }
        }
    }
    close(fd);
    return rc;
}

static int cmd_diag(int argc, char **argv)
{
    const char *port = "/dev/ttyS1";
    int burst = 50;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) port = argv[++i];
        else if (strcmp(argv[i], "--burst") == 0 && i + 1 < argc) burst = (int)strtol(argv[++i], nullptr, 10);
        else { fprintf(stderr, "Unknown diag arg: %s\n", argv[i]); return 1; }
    }
    if (burst < 1) burst = 1;

    int fd = open_serial_19200(port);
    if (fd < 0) return 1;

    uint8_t tx[12], rx[12], z = 0u, seq = 1u;
    int fails = 0;
    int r;

    printf("=== LIVE HARDWARE DIAGNOSTIC (%s, burst=%d) ===\n", port, burst);

    /* 1. Core IDs & System State */
    make_frame(tx, 0x20u, seq++, &z, 1);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r != 1 || rx[0] != 0x20u) { printf("FAIL 0x20 #1 (r=%d)\n", r); close(fd); return 1; }
    uint8_t num_ports = rx[3];
    printf("0x20 #1  : fw=v%u.%u dev_id=0x%02x%02x ports=%u mode=0x%02x flags=0x%02x\n",
           rx[7], rx[10], rx[5], rx[6], num_ports, rx[2], rx[9]);
    if (num_ports == 0u || num_ports > 24u) { printf("FAIL num_ports=%u\n", num_ports); fails++; }

    make_frame(tx, 0x20u, seq++, &z, 1);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r != 1 || rx[0] != 0x20u) { printf("FAIL 0x20 #2 (r=%d)\n", r); fails++; }
    else printf("0x20 #2  : flags=0x%02x (rst_bit=%u)\n", rx[9], (rx[9] >> 1) & 1u);

    make_frame(tx, 0x55u, seq++, &z, 1);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r != 1 || rx[0] != 0x55u) { printf("FAIL 0x55 (r=%d)\n", r); fails++; }
    else printf("0x55 PDID: 0x%02x%02x%02x%02x\n", rx[3], rx[4], rx[5], rx[6]);

    make_frame(tx, 0x40u, seq++, &z, 1);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r != 1 || rx[0] != 0x40u) { printf("FAIL 0x40 (r=%d)\n", r); fails++; }
    else {
        print_hex("0x40 chip", rx, 12);
        if (rx[3] != 0x20u || rx[4] != 0x22u || rx[5] != 0x24u) {
            printf("FAIL 0x40 chip list expected 20 22 24, got %02x %02x %02x\n", rx[3], rx[4], rx[5]);
            fails++;
        }
    }

    make_frame(tx, 0x23u, seq++, &z, 1);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r != 1 || rx[0] != 0x23u) { printf("FAIL 0x23 (r=%d)\n", r); fails++; }
    else {
        uint16_t cons = (uint16_t)(((uint16_t)rx[2] << 8) | rx[3]);
        uint16_t lim  = (uint16_t)(((uint16_t)rx[4] << 8) | rx[5]);
        printf("0x23 pwr : cons=%.1fW limit=%.1fW limit_mode=%u\n", cons / 10.0, lim / 10.0, rx[7]);
    }

    make_frame(tx, 0x27u, seq++, &z, 1);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r != 1 || rx[0] != 0x27u) { printf("FAIL 0x27 (r=%d)\n", r); fails++; }
    else {
        uint16_t bdg = (uint16_t)(((uint16_t)rx[3] << 8) | rx[4]);
        uint16_t grd = (uint16_t)(((uint16_t)rx[5] << 8) | rx[6]);
        printf("0x27 bank: bank=%u budget=%.1fW guard=%.1fW\n", rx[2], bdg / 10.0, grd / 10.0);
    }

    make_frame(tx, 0x2Bu, seq++, nullptr, 0);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r != 1 || rx[0] != 0x2Bu) { printf("FAIL 0x2B (r=%d)\n", r); fails++; }
    else printf("0x2B ext : uvlo=0x%02x ovlo=0x%02x limit_mode=%u\n", rx[2], rx[7], rx[9]);

    /* 2. 0x61 CRC & 0x63 Health */
    make_frame(tx, 0x61u, seq++, nullptr, 0);
    r = send_and_recv(fd, tx, rx, 2000u);
    if (r != 1 || rx[0] != 0x61u || rx[2] != 0u || rx[7] != 1u) {
        printf("FAIL 0x61 (r=%d)\n", r);
        if (r == 1) print_hex("0x61 raw", rx, 12);
        fails++;
    } else {
        printf("0x61 CRC : calc=0x%02x%02x stored=0x%02x%02x match=%u tag=%c%c.%u\n",
               rx[3], rx[4], rx[5], rx[6], rx[7], rx[8], rx[9], rx[10]);
    }

    uint32_t up0 = 0u;
    uint8_t err0 = 0u, rel0 = 0u, chips = 0u;
    make_frame(tx, 0x63u, seq++, nullptr, 0);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r != 1 || rx[0] != 0x63u || rx[2] != 0u || rx[10] < 1u || rx[10] > 12u) {
        printf("FAIL 0x63 (r=%d)\n", r);
        if (r == 1) print_hex("0x63 raw", rx, 12);
        fails++;
    } else {
        up0 = ((uint32_t)rx[3] << 24) | ((uint32_t)rx[4] << 16) |
              ((uint32_t)rx[5] << 8)  |  (uint32_t)rx[6];
        err0 = rx[7]; rel0 = rx[8]; chips = rx[10];
        printf("0x63 hlth: uptime=%ums i2c_err=%u bcm_reload=%u flags=0x%02x chips=%u\n",
               up0, err0, rel0, rx[9], chips);
        if (chips != 3u) { printf("FAIL expected 3 chips, got %u\n", chips); fails++; }
        if (err0 != 0u) { printf("WARN i2c_err_cnt=%u\n", err0); }
        if (rel0 != 1u) { printf("WARN bcm_reload_cnt=%u\n", rel0); }
    }

    /* 3. 0x62 Chip & Port Table Inspection */
    printf("--- 0x62 BCM59121 Chips & Ports ---\n");
    for (uint8_t c = 0u; c < chips; c++) {
        uint8_t args[9] = { c, 0u, 0, 0, 0, 0, 0, 0, 0 };
        make_frame(tx, 0x62u, seq++, args, 9);
        r = send_and_recv(fd, tx, rx, 1000u);
        if (r != 1 || rx[0] != 0x62u || rx[2] != 0u) {
            printf("FAIL 0x62 chip=%u p=0 (r=%d)\n", c, r);
            fails++;
            continue;
        }
        printf("  chip%u addr=0x%02x rst_cause=0x%02x bank=%u :", c, rx[4], rx[5], rx[6]);
        if (rx[5] != 0x00u && rx[5] != 0x0Fu) printf(" [WARN unexpected rst_cause]");
        for (uint8_t p = 0u; p < 8u; p++) {
            args[0] = c; args[1] = p;
            make_frame(tx, 0x62u, seq++, args, 9);
            r = send_and_recv(fd, tx, rx, 1000u);
            if (r != 1 || rx[0] != 0x62u || rx[2] != 0u) { printf(" [FAIL p%u]", p); fails++; continue; }
            uint16_t pdw = (uint16_t)(((uint16_t)rx[9] << 8) | rx[10]);
            printf(" p%u(st=%u,c=%u,%u.%uW)", p, rx[7], rx[8], pdw / 10u, pdw % 10u);
        }
        printf("\n");
    }

    /* 4. All 24 Ports: 0x21, 0x25, 0x26, 0x30 */
    printf("--- 24-Port Telemetry & Config ---\n");
    for (uint8_t p = 0u; p < num_ports; p++) {
        uint8_t st_b = 0xFFu, en = 0xFFu, mode = 0xFFu, lim_w = 0u, prio = 0xFFu, ltype = 0xFFu;
        uint8_t rx21[12] = {}, rx25[12] = {}, rx26[12] = {}, rx30[12] = {};
        make_frame(tx, 0x21u, seq++, &p, 1);
        if (send_and_recv(fd, tx, rx21, 1000u) == 1 && rx21[0] == 0x21u) { st_b = rx21[3]; lim_w = rx21[7]; }
        else { fails++; printf("FAIL 0x21 p%u\n", p); }

        make_frame(tx, 0x25u, seq++, &p, 1);
        if (send_and_recv(fd, tx, rx25, 1000u) == 1 && rx25[0] == 0x25u) { en = rx25[3]; }
        else { fails++; printf("FAIL 0x25 p%u\n", p); }

        make_frame(tx, 0x26u, seq++, &p, 1);
        if (send_and_recv(fd, tx, rx26, 1000u) == 1 && rx26[0] == 0x26u) { mode = rx26[3]; ltype = rx26[4]; prio = rx26[6]; }
        else { fails++; printf("FAIL 0x26 p%u\n", p); }

        make_frame(tx, 0x30u, seq++, &p, 1);
        if (send_and_recv(fd, tx, rx30, 1000u) == 1 && rx30[0] == 0x30u) {
            uint16_t v = (uint16_t)(((uint16_t)rx30[3] << 8) | rx30[4]);
            uint16_t i = (uint16_t)(((uint16_t)rx30[5] << 8) | rx30[6]);
            int t = (int)(int16_t)(((uint16_t)rx30[7] << 8) | rx30[8]);
            uint16_t pw = (uint16_t)(((uint16_t)rx30[9] << 8) | rx30[10]);
            printf("  p%02u: st=%u en=%u mode=%u ltype=%u prio=%u lim=%2uW | %4.1fV %4umA %4dC %4.1fW\n",
                   p, st_b, en, mode, ltype, prio, lim_w, v / 10.0, i, t, pw / 10.0);
        } else {
            fails++;
            printf("FAIL 0x30 p%u\n", p);
        }
    }

    /* 5. Flash / Config Registers via 0x60 */
    printf("--- 0x60 Memory & Config Checks ---\n");
    const uint32_t addrs[4] = { 0x00300000u, 0x00100000u, 0x0001F000u, 0x0001FC00u };
    const char *names[4] = { "CONFIG0/1", "LDROM    ", "DF_HDR   ", "IAP_FLAG " };
    for (int k = 0; k < 4; k++) {
        uint8_t a[9] = { (uint8_t)(addrs[k] >> 24), (uint8_t)(addrs[k] >> 16),
                         (uint8_t)(addrs[k] >> 8),  (uint8_t)(addrs[k] & 0xFFu), 0, 0, 0, 0, 0 };
        make_frame(tx, 0x60u, seq++, a, 9);
        r = send_and_recv(fd, tx, rx, 1000u);
        if (r != 1 || rx[0] != 0x60u || rx[2] != 0u) {
            printf("FAIL 0x60 %s (r=%d)\n", names[k], r);
            fails++;
            continue;
        }
        uint32_t w0 = (uint32_t)rx[3] | ((uint32_t)rx[4] << 8) | ((uint32_t)rx[5] << 16) | ((uint32_t)rx[6] << 24);
        uint32_t w1 = (uint32_t)rx[7] | ((uint32_t)rx[8] << 8) | ((uint32_t)rx[9] << 16) | ((uint32_t)rx[10] << 24);
        printf("  %s @ 0x%08x: w0=0x%08x w1=0x%08x\n", names[k], addrs[k], w0, w1);
        if (k == 0 && (w0 != 0xF82FFF7Fu || w1 != 0xFFFFFFFFu)) {
            printf("FAIL CONFIG0/1 unexpected!\n");
            fails++;
        }
        if (k == 3 && w0 == 0xDEADBEEFu) {
            printf("FAIL IAP_FLAG stuck at 0xDEADBEEF!\n");
            fails++;
        }
    }

    /* 6. UART1 Resilience: 0xFE bad checksum, 0xFD short frame, recovery, burst */
    printf("--- UART1 Resilience Checks ---\n");
    make_frame(tx, 0x20u, seq++, &z, 1);
    tx[11] ^= 0x55u;
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r != 1 || rx[0] != 0xFEu) { printf("FAIL 0xFE bad-csum (r=%d, rx0=0x%02x)\n", r, rx[0]); fails++; }
    else printf("  0xFE bad-checksum : PASS\n");

    tcflush(fd, TCIFLUSH);
    uint8_t short5[5] = { 0x20u, seq++, 0x00u, 0xFFu, 0xFFu };
    if (write_all(fd, short5, 5) != 0) { fails++; }
    else {
        msleep(80u);
        ssize_t n = read_exact_timeout(fd, rx, 12, 1000u);
        if (n != 12 || frame_csum(rx) != rx[11] || rx[0] != 0xFDu) {
            printf("FAIL 0xFD short-frame (n=%zd, rx0=0x%02x)\n", n, n > 0 ? rx[0] : 0);
            fails++;
        } else {
            printf("  0xFD short-frame  : PASS\n");
        }
    }

    make_frame(tx, 0x20u, seq++, &z, 1);
    r = send_and_recv(fd, tx, rx, 1000u);
    if (r != 1 || rx[0] != 0x20u) { printf("FAIL post-error 0x20 recovery (r=%d)\n", r); fails++; }
    else printf("  0x20 recovery     : PASS\n");

    int burst_err = 0;
    uint32_t up1 = up0;
    uint8_t err1 = err0, rel1 = rel0;
    for (int i = 0; i < burst; i++) {
        uint8_t p = (uint8_t)(i % num_ports);
        make_frame(tx, 0x30u, seq++, &p, 1);
        r = send_and_recv(fd, tx, rx, 1000u);
        if (r != 1 || rx[0] != 0x30u) { burst_err++; continue; }
        make_frame(tx, 0x63u, seq++, nullptr, 0);
        r = send_and_recv(fd, tx, rx, 1000u);
        if (r != 1 || rx[0] != 0x63u || rx[2] != 0u) { burst_err++; continue; }
        uint32_t u = ((uint32_t)rx[3] << 24) | ((uint32_t)rx[4] << 16) |
                     ((uint32_t)rx[5] << 8)  |  (uint32_t)rx[6];
        if (u < up1) { printf("FAIL uptime went backwards (%u < %u)!\n", u, up1); fails++; }
        up1 = u; err1 = rx[7]; rel1 = rx[8];
    }
    if (burst_err != 0) { printf("FAIL burst_err=%d/%d\n", burst_err, burst); fails++; }
    else printf("  %dx2 burst test  : PASS (0 errors, uptime %u->%u ms, i2c_err %u->%u, reload %u->%u)\n",
                burst, up0, up1, err0, err1, rel0, rel1);
    if (err1 != err0) { printf("WARN i2c_err incremented during burst (%u->%u)\n", err0, err1); }
    if (rel1 != rel0) { printf("WARN bcm_reload incremented during burst (%u->%u)\n", rel0, rel1); }

    close(fd);
    if (fails == 0) {
        printf("=== DIAG PASS (0 failures) ===\n");
        return 0;
    }
    printf("=== DIAG FAIL (%d failures) ===\n", fails);
    return 1;
}

static int cmd_dump(int argc, char **argv)
{
    const char *port = "/dev/ttyS1";
    const char *out_path = nullptr;
    uint32_t base_addr = 0u;
    uint32_t len = 0u;
    int have_addr = 0, have_len = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) port = argv[++i];
        else if (strcmp(argv[i], "--addr") == 0 && i + 1 < argc) { base_addr = (uint32_t)strtoul(argv[++i], nullptr, 0); have_addr = 1; }
        else if (strcmp(argv[i], "--len") == 0 && i + 1 < argc)  { len = (uint32_t)strtoul(argv[++i], nullptr, 0); have_len = 1; }
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc)  out_path = argv[++i];
        else { fprintf(stderr, "Unknown dump arg: %s\n", argv[i]); return 1; }
    }
    if (!have_addr || !have_len || !out_path || len == 0u || (len % 8u) != 0u) {
        fprintf(stderr, "ERROR: dump requires --addr <hex> --len <multiple-of-8> --out <file>\n");
        return 1;
    }
    uint8_t *buf = (uint8_t *)malloc(len);
    if (!buf) { fprintf(stderr, "ERROR: OOM\n"); return 1; }
    int fd = open_serial_19200(port);
    if (fd < 0) { free(buf); return 1; }

    for (uint32_t off = 0; off < len; off += 8u) {
        uint32_t addr = base_addr + off;
        uint8_t args[9] = {
            (uint8_t)(addr >> 24), (uint8_t)(addr >> 16),
            (uint8_t)(addr >> 8),  (uint8_t)(addr & 0xFFu),
            0, 0, 0, 0, 0
        };
        uint8_t tx[12], rx[12];
        make_frame(tx, 0x60u, (uint8_t)((off >> 3) & 0xFFu), args, 9);
        int ok = 0;
        for (int tries = 0; tries < 3; tries++) {
            int r = send_and_recv(fd, tx, rx, 1000u);
            if (r == 1 && rx[0] == 0x60u && rx[2] == 0u) {
                memcpy(buf + off, rx + 3, 8);
                ok = 1;
                break;
            }
            if (r == 1 && rx[0] == 0x60u && rx[2] == 0xFFu) {
                fprintf(stderr, "ERROR: 0x60 rejected address 0x%08x\n", addr);
                break;
            }
            msleep(20u);
        }
        if (!ok) {
            fprintf(stderr, "ERROR: dump failed at 0x%08x\n", addr);
            close(fd);
            free(buf);
            return 1;
        }
    }
    close(fd);

    FILE *fp = fopen(out_path, "wb");
    if (!fp || fwrite(buf, 1, len, fp) != len || fclose(fp) != 0) {
        fprintf(stderr, "ERROR: failed writing %s\n", out_path);
        free(buf);
        return 1;
    }
    char sha[65];
    sha256_hex(buf, len, sha);
    printf("DUMP OK: 0x%08x (%u B) -> %s SHA-256=%s\n", base_addr, len, out_path, sha);
    free(buf);
    return 0;
}

static int cmd_reset_chip(int argc, char **argv)
{
    const char *port = "/dev/ttyS1";
    uint32_t mask = 0u;
    int have_mask = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) port = argv[++i];
        else if (strcmp(argv[i], "--mask") == 0 && i + 1 < argc) { mask = (uint32_t)strtoul(argv[++i], nullptr, 16); have_mask = 1; }
        else { fprintf(stderr, "Unknown reset-chip arg: %s\n", argv[i]); return 1; }
    }
    if (!have_mask || mask == 0u || mask > 0xFFFFu) {
        fprintf(stderr, "ERROR: reset-chip requires --mask <hex 0001..ffff>\n");
        return 1;
    }
    int fd = open_serial_19200(port);
    if (fd < 0) return 1;

    uint8_t args[2] = { (uint8_t)((mask >> 8) & 0xFFu), (uint8_t)(mask & 0xFFu) };
    uint8_t tx[12], rx[12];
    uint8_t rel_before = 0u;
    make_frame(tx, 0x63u, 0x00u, nullptr, 0);
    int r = send_and_recv(fd, tx, rx, 2000u);
    if (r != 1 || rx[0] != 0x63u || rx[2] != 0u) {
        fprintf(stderr, "ERROR: pre-reset 0x63 failed (r=%d)\n", r);
        close(fd);
        return 1;
    }
    rel_before = rx[8];
    printf("Pre-reset health: i2c_err=%u bcm_reload=%u chips=%u\n", rx[7], rel_before, rx[10]);

    make_frame(tx, 0x50u, 0x01u, args, 2);
    r = send_and_recv(fd, tx, rx, 2000u);
    if (r != 1 || rx[0] != 0x50u) {
        fprintf(stderr, "ERROR: 0x50 reset-chip reply failed (r=%d, rx0=0x%02x)\n", r, r == 1 ? rx[0] : 0);
        close(fd);
        return 1;
    }
    print_hex("0x50 reply", rx, 12);
    printf("Polling 0x63 up to 22 s for non-blocking 256-chunk BCM59121 RAM reload...\n");

    uint8_t seq = 2u;
    int reloaded = 0;
    for (int sec = 1; sec <= 22; sec++) {
        msleep(1000u);
        make_frame(tx, 0x63u, seq++, nullptr, 0);
        r = send_and_recv(fd, tx, rx, 2000u);
        if (r != 1 || rx[0] != 0x63u || rx[2] != 0u) {
            fprintf(stderr, "ERROR: post-reset 0x63 failed at %ds (r=%d)\n", sec, r);
            close(fd);
            return 1;
        }
        if (rx[8] > rel_before) {
            uint32_t up = ((uint32_t)rx[3] << 24) | ((uint32_t)rx[4] << 16) |
                          ((uint32_t)rx[5] << 8)  |  (uint32_t)rx[6];
            print_hex("Post-reset 0x63", rx, 12);
            printf("RELOAD CONFIRMED at %ds: uptime=%u ms i2c_err=%u bcm_reload=%u->%u chips=%u\n",
                   sec, up, rx[7], rel_before, rx[8], rx[10]);
            reloaded = 1;
            break;
        }
    }
    if (!reloaded) {
        uint32_t up = ((uint32_t)rx[3] << 24) | ((uint32_t)rx[4] << 16) |
                      ((uint32_t)rx[5] << 8)  |  (uint32_t)rx[6];
        print_hex("Timeout 0x63", rx, 12);
        printf("Post-reset timeout (22s): uptime=%u ms i2c_err=%u bcm_reload=%u->%u flags=0x%02x chips=%u\n",
               up, rx[7], rel_before, rx[8], rx[9], rx[10]);
    }
    close(fd);
    return (reloaded && rx[7] == 0u && rx[10] > 0u) ? 0 : 1;
}

static int cmd_flash(int argc, char **argv)
{
    if (argc < 1) {
        fprintf(stderr, "ERROR: flash requires <image.bin>\n");
        return 1;
    }
    const char *image_path = argv[0];
    const char *port = "/dev/ttyS1";
    int confirm = 0, already_ldrom = 0, verify_patch = 0, clear_config = 1;
    uint32_t chunk_delay_ms = 120u;
    uint32_t step_scale_pct = 100u;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) port = argv[++i];
        else if (strcmp(argv[i], "--i-understand-this-erases-aprom") == 0) confirm = 1;
        else if (strcmp(argv[i], "--already-in-ldrom") == 0) already_ldrom = 1;
        else if (strcmp(argv[i], "--no-clear-config") == 0) clear_config = 0;
        else if (strcmp(argv[i], "--verify-patch") == 0) verify_patch = 1;
        else if (strcmp(argv[i], "--chunk-delay-ms") == 0 && i + 1 < argc) chunk_delay_ms = (uint32_t)strtoul(argv[++i], nullptr, 10);
        else if (strcmp(argv[i], "--step-scale-pct") == 0 && i + 1 < argc) step_scale_pct = (uint32_t)strtoul(argv[++i], nullptr, 10);
        else { fprintf(stderr, "Unknown flash arg: %s\n", argv[i]); return 1; }
    }
    if (!confirm) {
        fprintf(stderr, "REFUSED: pass --i-understand-this-erases-aprom to execute destructive UART IAP.\n");
        return 2;
    }
    uint8_t img[APROM_SIZE];
    uint16_t crc = 0;
    char sha[65];
    if (load_and_verify_aprom(image_path, img, &crc, sha) != 0) return 1;
    printf("Image verified: %s (%u B) CRC-16/BUYPASS=0x%04x SHA-256=%s\n", image_path, APROM_SIZE, crc, sha);

    uint32_t poll_ms = (1000u * step_scale_pct) / 100u;
    if (poll_ms < 50u) poll_ms = 50u;
    uint32_t t_1s   = (1000u * step_scale_pct) / 100u;
    uint32_t t_1500 = (1500u * step_scale_pct) / 100u;
    uint32_t t_2s   = (2000u * step_scale_pct) / 100u;
    uint32_t t_5s   = (5000u * step_scale_pct) / 100u;
    uint32_t t_10s  = (10000u * step_scale_pct) / 100u;
    uint32_t t_18500 = (18500u * step_scale_pct) / 100u;

    int fd = open_serial_19200(port);
    if (fd < 0) return 1;

    uint8_t f_clr_cfg[12], f_clr_img[12], f_poll[12], rx[12];
    uint8_t aa = 0xAAu, z = 0x00u;
    make_frame(f_clr_cfg, 0xE0u, 0xE0u, &aa, 1);
    make_frame(f_clr_img, 0xE0u, 0xC0u, &aa, 1);
    make_frame(f_poll,    0x20u, 0x00u, &z,  1);

    if (already_ldrom) {
        printf("Recovery mode (--already-in-ldrom): verifying APROM is silent on 0x20...\n");
        int r = send_and_recv(fd, f_poll, rx, poll_ms);
        if (r == 1 && rx[0] == 0x20u) {
            fprintf(stderr, "ABORT: APROM is STILL alive. Do not use --already-in-ldrom.\n");
            close(fd);
            return 3;
        }
        printf("LDROM entry confirmed (APROM silent on 0x20).\n");
    } else {
        if (clear_config) {
            if (write_all(fd, f_clr_cfg, 12) != 0) { close(fd); return 1; }
            msleep(t_1s);
        }
        int entered = 0;
        for (int attempt = 1; attempt <= 3; attempt++) {
            if (write_all(fd, f_clr_img, 12) != 0) { close(fd); return 1; }
            msleep(t_1500);
            int r = send_and_recv(fd, f_poll, rx, poll_ms);
            if (r == 1 && rx[0] == 0x20u) {
                printf("APROM still alive (attempt %d/3), retrying E0 C0 AA...\n", attempt);
                msleep(t_2s);
                continue;
            }
            printf("LDROM entry confirmed (APROM silent on 0x20). Waiting for APROM erase...\n");
            msleep(t_18500);
            entered = 1;
            break;
        }
        if (!entered) {
            fprintf(stderr, "ABORT: APROM still answered 0x20 after 3 E0 C0 AA attempts; no chunks streamed.\n");
            close(fd);
            return 3;
        }
    }

    tcflush(fd, TCIFLUSH);
    uint8_t pkt[4u + IAP_CHUNK_SIZE];
    size_t chunk_idx = 0;
    for (uint32_t off = 0; off < APROM_SIZE; off += IAP_CHUNK_SIZE) {
        size_t take = APROM_SIZE - off;
        if (take > IAP_CHUNK_SIZE) take = IAP_CHUNK_SIZE;
        pkt[0] = 0xE0u;
        pkt[1] = 0x80u;
        pkt[2] = (uint8_t)((off >> 8) & 0xFFu);
        pkt[3] = (uint8_t)(off & 0xFFu);
        memcpy(pkt + 4, img + off, take);
        msleep(chunk_delay_ms);
        if (write_all(fd, pkt, 4u + take) != 0) {
            close(fd);
            return 1;
        }
        chunk_idx++;
    }
    printf("Streamed %zu chunks (%u B APROM). Waiting to commit...\n", chunk_idx, APROM_SIZE);
    msleep(t_5s);
    const uint8_t commit[2] = { 0xE0u, 0x40u };
    if (write_all(fd, commit, 2) != 0) { close(fd); return 1; }
    msleep(t_10s);

    uint32_t vto = (2000u * step_scale_pct) / 100u;
    if (vto < 200u) vto = 200u;
    /* Match Comware 0x8182b280..0x8182b2cc: up to 10 retries, 2.0 s * scale between failed polls */
    int r = 0;
    for (int try_i = 1; try_i <= 10; try_i++) {
        r = send_and_recv(fd, f_poll, rx, vto);
        if (r == 1 && rx[0] == 0x20u) break;
        printf("Post-commit 0x20 poll %d/10 not ready (r=%d), retrying...\n", try_i, r);
        msleep(t_2s);
    }
    if (r != 1 || rx[0] != 0x20u) {
        fprintf(stderr, "ERROR: Post-commit 0x20 reply missing or invalid after 10 attempts (r=%d)\n", r);
        close(fd);
        return 4;
    }
    print_hex("Post-commit 0x20 reply", rx, 12);
    printf("Verified fw=v%u.%u dev_id=0x%02x%02x ports=%u\n", rx[7], rx[10], rx[5], rx[6], rx[3]);

    if (verify_patch) {
        uint8_t f61[12], f63[12];
        int is_track_a = 0, is_track_b = 0;
        make_frame(f61, 0x61u, 0x01u, nullptr, 0);
        make_frame(f63, 0x63u, 0x02u, nullptr, 0);
        r = send_and_recv(fd, f61, rx, vto);
        if (r == 1 && rx[0] == 0x61u && rx[2] == 0u && rx[7] == 1u) {
            if (rx[8] == 'P' && rx[9] == '2') is_track_a = 1;
            else if (rx[8] == 'C' && rx[9] == 'R') is_track_b = 1;
        }
        if (!is_track_a && !is_track_b) {
            fprintf(stderr, "ERROR: Post-commit 0x61 verification failed (r=%d)\n", r);
            if (r == 1) print_hex("Post-commit 0x61 reply", rx, 12);
            close(fd);
            return 5;
        }
        print_hex("Post-commit 0x61 reply", rx, 12);

        r = send_and_recv(fd, f63, rx, vto);
        if (is_track_b) {
            if (r != 1 || rx[0] != 0x63u || rx[2] != 0u || rx[10] < 1u || rx[10] > 12u) {
                fprintf(stderr, "ERROR: Post-commit 0x63 Track B verification failed (r=%d)\n", r);
                if (r == 1) print_hex("Post-commit 0x63 reply", rx, 12);
                close(fd);
                return 6;
            }
        } else {
            if (r != 1 || rx[0] != 0x63u || rx[2] != 0u || rx[10] != 'A') {
                fprintf(stderr, "ERROR: Post-commit 0x63 verification failed (r=%d)\n", r);
                if (r == 1) print_hex("Post-commit 0x63 reply", rx, 12);
                close(fd);
                return 6;
            }
        }
        print_hex("Post-commit 0x63 reply", rx, 12);
    }

    close(fd);
    printf("IAP stream complete.\n");
    return 0;
}

static int b64_val(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int cmd_b64dec(const char *out_path)
{
    FILE *fp = fopen(out_path, "wb");
    if (!fp) { fprintf(stderr, "ERROR: open(%s): %s\n", out_path, strerror(errno)); return 1; }
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    int q[4], qlen = 0, ch;
    size_t total = 0;
    while ((ch = fgetc(stdin)) != EOF) {
        if (ch == '=') {
            q[qlen++] = -2;
        } else {
            int v = b64_val(ch);
            if (v < 0) continue;
            q[qlen++] = v;
        }
        if (qlen == 4) {
            uint8_t out[3];
            size_t emit = 3;
            int v0 = q[0], v1 = q[1], v2 = q[2], v3 = q[3];
            if (v0 < 0 || v1 < 0) break;
            out[0] = (uint8_t)((v0 << 2) | (v1 >> 4));
            if (v2 == -2) {
                emit = 1;
            } else if (v3 == -2) {
                out[1] = (uint8_t)(((v1 & 0x0F) << 4) | (v2 >> 2));
                emit = 2;
            } else {
                out[1] = (uint8_t)(((v1 & 0x0F) << 4) | (v2 >> 2));
                out[2] = (uint8_t)(((v2 & 0x03) << 6) | v3);
            }
            if (fwrite(out, 1, emit, fp) != emit) { fclose(fp); return 1; }
            sha256_update(&ctx, out, emit);
            total += emit;
            qlen = 0;
        }
    }
    fclose(fp);
    uint8_t dig[32];
    sha256_final(&ctx, dig);
    static const char hx[] = "0123456789abcdef";
    char sha[65];
    for (int i = 0; i < 32; i++) {
        sha[i * 2]     = hx[(dig[i] >> 4) & 0xFu];
        sha[i * 2 + 1] = hx[dig[i] & 0xFu];
    }
    sha[64] = '\0';
    printf("B64DEC OK: %zu B -> %s SHA-256=%s\n", total, out_path, sha);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <dry-run|probe|diag|dump|flash|b64dec> ...\n", argv[0]);
        return 1;
    }
    const char *sub = argv[1];
    if (strcmp(sub, "dry-run") == 0 && argc == 3) return cmd_dry_run(argv[2]);
    if (strcmp(sub, "probe") == 0)                return cmd_probe(argc - 2, argv + 2);
    if (strcmp(sub, "diag") == 0)                 return cmd_diag(argc - 2, argv + 2);
    if (strcmp(sub, "dump") == 0)                 return cmd_dump(argc - 2, argv + 2);
    if (strcmp(sub, "reset-chip") == 0)           return cmd_reset_chip(argc - 2, argv + 2);
    if (strcmp(sub, "flash") == 0)                return cmd_flash(argc - 2, argv + 2);
    if (strcmp(sub, "b64dec") == 0 && argc == 3)  return cmd_b64dec(argv[2]);
    fprintf(stderr, "Unknown or malformed command: %s\n", sub);
    return 1;
}
