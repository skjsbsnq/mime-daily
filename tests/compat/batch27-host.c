/* Linux host fixture for the fixed TPM transport and durable boot records.
 * Central acceptance: clang -std=gnu23 -Iinclude -pthread tests/compat/batch27-host.c -o <output> */
#define _GNU_SOURCE
#include "../../host/vmm/boot_record.c"
#include "../../host/vmm/tpm.c"
#include <assert.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/wait.h>

void mime_log(MimeLogLevel level, const char *format, ...)
{
    (void)level;
    (void)format;
}

uint64_t mime_now_ns(void)
{
    struct timespec ts;
    assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

/* Only the peer fd receives the command. Nothing in this fixture opens a TPM device. */
static void exchange(const uint8_t *reply, size_t size, uint64_t status, uint64_t result)
{
    static const uint8_t command[] = {0x80,1,0,0,0,22,0,0,1,0x7a,0,0,0,6,0,0,1,5,0,0,0,1};
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0);
    if (reply)
        assert(write(pair[1], reply, size) == (ssize_t)size);
    uint64_t value = UINT64_MAX;
    assert(query_property(pair[0], 0x105, &value) == status);
    assert(value == result);
    uint8_t wire[32];
    assert(read(pair[1], wire, sizeof(wire)) == sizeof(command));
    assert(!memcmp(wire, command, sizeof(command)));
    close(pair[0]);
    close(pair[1]);
}

static void tpm_cases(void)
{
    uint8_t reply[] = {0x80,1,0,0,0,27,0,0,0,0,1,0,0,0,6,0,0,0,1,0,0,1,5,1,2,3,4};
    exchange(reply, sizeof(reply), MIME_HC_STATUS_OK, (5ull << 40) | MIME_TPM_MORE | 0x01020304);
    reply[22]++;
    exchange(reply, sizeof(reply), MIME_HC_STATUS_OK, (6ull << 40) | MIME_TPM_MORE | 0x01020304);
    reply[21] = 2;
    exchange(reply, sizeof(reply), MIME_HC_STATUS_OK, MIME_TPM_EMPTY);
    reply[18] = 2;
    exchange(reply, sizeof(reply), MIME_HC_STATUS_IO_ERROR, UINT64_MAX);
    exchange(reply, 9, MIME_HC_STATUS_IO_ERROR, UINT64_MAX);
    uint8_t empty[] = {0x80,1,0,0,0,19,0,0,0,0,0,0,0,0,6,0,0,0,0};
    exchange(empty, sizeof(empty), MIME_HC_STATUS_OK, MIME_TPM_EMPTY);
    uint8_t rejected[] = {0x80,1,0,0,0,10,0,0,1,1};
    exchange(rejected, sizeof(rejected), MIME_HC_STATUS_OK, MIME_TPM_REJECTED | 0x101);
    rejected[5] = 11;
    exchange(rejected, sizeof(rejected), MIME_HC_STATUS_IO_ERROR, UINT64_MAX);
    exchange(nullptr, 0, MIME_HC_STATUS_TIMEOUT, UINT64_MAX);
}

static void stalled_request(int output, uint32_t property)
{
    (void)output;
    (void)property;
    for (;;)
        pause();
}

static void completed_request(int output, uint32_t property)
{
    TpmReply reply = {MIME_HC_STATUS_OK, property};
    assert(write(output, &reply, sizeof(reply)) == sizeof(reply));
    _exit(0);
}

static void *cancel_request(void *unused)
{
    (void)unused;
    uint64_t deadline = mime_now_ns() + 1000000000ull;
    assert(cancel_query(8, 11) == MIME_HC_STATUS_NOT_FOUND);
    uint64_t status;
    do {
        status = cancel_query(7, 11);
        assert(mime_now_ns() < deadline);
        if (status == MIME_HC_STATUS_NOT_FOUND)
            usleep(1000);
    } while (status == MIME_HC_STATUS_NOT_FOUND);
    assert(status == MIME_HC_STATUS_OK);
    return nullptr;
}

static void broker_cases(void)
{
    uint64_t value = UINT64_MAX;
    assert(broker_query(0x105, 7, 11, &value, stalled_request) == MIME_HC_STATUS_TIMEOUT);
    assert(value == UINT64_MAX);
    uint64_t deadline = mime_now_ns() + 1000000000ull;
    while (!reap_child()) {
        assert(mime_now_ns() < deadline);
        usleep(1000);
    }
    pthread_t cancel;
    assert(pthread_create(&cancel, nullptr, cancel_request, nullptr) == 0);
    assert(broker_query(0x105, 7, 11, &value, stalled_request) == MIME_HC_STATUS_CANCELLED);
    assert(pthread_join(cancel, nullptr) == 0);
    deadline = mime_now_ns() + 1000000000ull;
    while (!reap_child()) {
        assert(mime_now_ns() < deadline);
        usleep(1000);
    }
    assert(broker_query(0x105, 7, 11, &value, completed_request) == MIME_HC_STATUS_OK);
    assert(value == 0x105);
}

static void boot_cases(void)
{
    char path[] = "mime-boot-record-XXXXXX";
    assert(mkdtemp(path));
    char *canonical = realpath(path, nullptr);
    assert(canonical);
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        mime_boot_begin(canonical);
        uint64_t first = mime_boot_note(MIME_BOOT_DRIVER_START, 101);
        uint64_t second = mime_boot_note(MIME_BOOT_DRIVER_START, 202);
        assert(first && second && first != second);
        mime_boot_note(MIME_BOOT_DRIVER_FAILED, second);
        assert(history.current.summary.failed_name == 202);
        mime_boot_note(MIME_BOOT_DRIVER_DONE, second);
        assert(history.current.active[0].id == (uint32_t)first);
        mime_boot_note(MIME_BOOT_FORCE_REQUESTED, 0);
        _exit(0); /* no guest halt or successful boot notification */
    }
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    mime_boot_begin(canonical);
    assert(history.previous.summary.generation == 1 && history.current.summary.generation == 2);
    assert(history.previous.summary.force_requested && !history.previous.summary.terminal);
    assert(history.previous.active[0].identity == 101 && history.previous.summary.failed_name == 202);
    uint64_t attempt = mime_boot_note(MIME_BOOT_DRIVER_START, 303);
    mime_boot_note(MIME_BOOT_DRIVER_DONE, attempt - (1ull << 32));
    assert(history.current.active[0].identity == 303);
    mime_boot_note(MIME_BOOT_DRIVER_DONE, attempt);
    assert(mime_boot_note(MIME_BOOT_READY, 0));
    mime_boot_note(MIME_BOOT_SHUTDOWN_FAILED, 0xc0000185u);
    mime_boot_note(MIME_BOOT_CLEAN, 0);
    BootFile durable = {};
    assert(read_history(&durable));
    assert(durable.current.summary.accepted && durable.current.summary.terminal == 1);
    assert(durable.current.summary.completed_name == 303);
    assert(durable.current.shutdown_status == 0xc0000185u);
    printf("Boot record fixture: %u durable publications in %llu us\n", publications,
           (unsigned long long)(publication_ns / 1000));
    struct stat st;
    assert(stat(path, &st) == 0 && mime_boot_directory_protected(&st));
    int alias = openat(directory, ".", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    assert(alias >= 0 && fstat(alias, &st) == 0 && mime_boot_directory_protected(&st));
    close(alias);
    ((uint8_t *)&durable)[sizeof(durable) - 1] ^= 1;
    assert(fsetxattr(directory, record_attribute, &durable, sizeof(durable), 0) == 0);
    assert(!read_history(&durable));
    assert(fremovexattr(directory, record_attribute) == 0);
    close(directory);
    assert(rmdir(path) == 0);
    free(canonical);
}

int main(void)
{
    tpm_cases();
    broker_cases();
    boot_cases();
    return 0;
}
