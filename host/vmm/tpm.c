#include "vmm.h"
#include <mime/tpm.h>

#ifdef __linux__
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>

/* Keep the device operation and close in a killable child. A child still in
 * kernel I/O after SIGKILL must be reaped before another query can start. */
static pthread_mutex_t tpm_mutex = PTHREAD_MUTEX_INITIALIZER;
static pid_t tpm_child;
static pthread_mutex_t cancel_lock = PTHREAD_MUTEX_INITIALIZER;
static pid_t active_child;
static uint64_t active_owner, active_request;
static bool active_cancelled;

typedef struct {
    uint64_t status, value;
} TpmReply;

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Only the property number comes from the VM. The Linux resource manager owns the command session. */
static uint64_t query_property(int fd, uint32_t property, uint64_t *value)
{
    uint8_t command[] = {0x80,1, 0,0,0,22, 0,0,1,0x7a, 0,0,0,6, 0,0,1,(uint8_t)property, 0,0,0,1};
    uint64_t deadline = mime_now_ns() + 2000000000ull;
    if (write(fd, command, sizeof(command)) != (ssize_t)sizeof(command))
        return MIME_HC_STATUS_IO_ERROR;
    struct pollfd waiter = {.fd = fd, .events = POLLIN};
    uint8_t reply[28];
    ssize_t n;
    for (;;) {
        uint64_t now = mime_now_ns();
        if (now >= deadline)
            return MIME_HC_STATUS_TIMEOUT;
        int ready = poll(&waiter, 1, (int)((deadline - now + 999999) / 1000000));
        if (ready < 0 && errno == EINTR)
            continue;
        if (!ready)
            return MIME_HC_STATUS_TIMEOUT;
        if (ready != 1 || waiter.revents != POLLIN)
            return MIME_HC_STATUS_IO_ERROR;
        n = read(fd, reply, sizeof(reply));
        if (n >= 0 || (errno != EINTR && errno != EAGAIN))
            break;
    }
    if (n < 10 || reply[0] != 0x80 || reply[1] != 1 || be32(reply + 2) != (uint32_t)n)
        return MIME_HC_STATUS_IO_ERROR;
    if (be32(reply + 6) != 0) {
        if (n != 10)
            return MIME_HC_STATUS_IO_ERROR;
        /* Preserve the TPM's response code in the guest command response. */
        *value = MIME_TPM_REJECTED | be32(reply + 6);
        return MIME_HC_STATUS_OK;
    }
    if (n < 19 || reply[10] > 1 || be32(reply + 11) != 6)
        return MIME_HC_STATUS_IO_ERROR;
    if (n == 19 && !be32(reply + 15) && !reply[10]) {
        *value = MIME_TPM_EMPTY;
        return MIME_HC_STATUS_OK;
    }
    if (n != 27 || be32(reply + 15) != 1 || be32(reply + 19) < property)
        return MIME_HC_STATUS_IO_ERROR;
    uint32_t returned = be32(reply + 19);
    /* A fixed-group search ends before variable properties. Their values never cross the ABI. */
    if (returned >= 0x200) {
        *value = MIME_TPM_EMPTY;
        return MIME_HC_STATUS_OK;
    }
    *value = ((uint64_t)(returned & 0xff) << 40) | ((uint64_t)reply[10] << 32) | be32(reply + 23);
    return MIME_HC_STATUS_OK;
}
static void query_child(int output, uint32_t property)
{
    TpmReply reply = {};
    int fd = open("/dev/tpmrm0", O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        reply.status = errno == EACCES || errno == EPERM ? MIME_HC_STATUS_ACCESS_DENIED :
                       errno == ENOENT || errno == ENODEV || errno == ENXIO ? MIME_HC_STATUS_UNSUPPORTED :
                       MIME_HC_STATUS_IO_ERROR;
    else {
        reply.status = query_property(fd, property, &reply.value);
        if (close(fd) && reply.status == MIME_HC_STATUS_OK)
            reply.status = MIME_HC_STATUS_IO_ERROR;
    }
    ssize_t sent;
    do {
        sent = write(output, &reply, sizeof(reply));
    } while (sent < 0 && errno == EINTR);
    _exit(sent == sizeof(reply) ? 0 : 1);
}

static bool reap_child(void)
{
    if (!tpm_child)
        return true;
    pid_t done;
    do {
        done = waitpid(tpm_child, nullptr, WNOHANG);
    } while (done < 0 && errno == EINTR);
    if (done == tpm_child || (done < 0 && errno == ECHILD))
        tpm_child = 0;
    return tpm_child == 0;
}

/* A stalled child must not retain the daemon's instance lock or VM descriptors. */
static bool isolate_child(int output, long open_max)
{
#ifdef SYS_close_range
    if ((!output || syscall(SYS_close_range, 0u, (unsigned)output - 1, 0u) == 0) &&
        syscall(SYS_close_range, (unsigned)output + 1, UINT_MAX, 0u) == 0)
        return true;
#endif
    if (open_max <= output || open_max > INT_MAX)
        return false;
    for (int fd = 0; fd < open_max; fd++)
        if (fd != output)
            close(fd);
    return true;
}

static uint64_t cancel_query(uint64_t owner, uint64_t request)
{
    if (!owner || !request)
        return MIME_HC_STATUS_INVALID;
    pthread_mutex_lock(&cancel_lock);
    uint64_t status = MIME_HC_STATUS_NOT_FOUND;
    if (active_child && active_owner == owner && active_request == request) {
        status = MIME_HC_STATUS_OK;
        if (kill(active_child, SIGKILL) && errno != ESRCH)
            status = MIME_HC_STATUS_IO_ERROR;
        else
            active_cancelled = true;
    }
    pthread_mutex_unlock(&cancel_lock);
    return status;
}

static uint64_t broker_query(uint32_t property, uint64_t owner, uint64_t id, uint64_t *value,
                             void (*request)(int, uint32_t))
{
    if (!reap_child())
        return MIME_HC_STATUS_BUSY;
    int channel[2];
    if (pipe2(channel, O_CLOEXEC))
        return MIME_HC_STATUS_IO_ERROR;
    long open_max = sysconf(_SC_OPEN_MAX);
    uint64_t deadline = mime_now_ns() + 2000000000ull;
    pthread_mutex_lock(&cancel_lock);
    pid_t child = _Fork();
    if (!child) {
        if (isolate_child(channel[1], open_max))
            request(channel[1], property);
        _exit(1);
    }
    if (child > 0) {
        active_child = child;
        active_owner = owner;
        active_request = id;
        active_cancelled = false;
    }
    pthread_mutex_unlock(&cancel_lock);
    close(channel[1]);
    uint64_t status = MIME_HC_STATUS_IO_ERROR;
    if (child > 0) {
        tpm_child = child;
        struct pollfd waiter = {.fd = channel[0], .events = POLLIN};
        TpmReply reply;
        bool received = false;
        for (;;) {
            uint64_t now = mime_now_ns();
            if (now >= deadline) {
                status = MIME_HC_STATUS_TIMEOUT;
                break;
            }
            int ready = poll(&waiter, 1, (int)((deadline - now + 999999) / 1000000));
            if (ready < 0 && errno == EINTR)
                continue;
            if (!ready)
                status = MIME_HC_STATUS_TIMEOUT;
            if (ready > 0 && (waiter.revents & POLLIN)) {
                ssize_t got;
                do {
                    got = read(channel[0], &reply, sizeof(reply));
                } while (got < 0 && errno == EINTR);
                received = got == sizeof(reply);
            }
            break;
        }
        pthread_mutex_lock(&cancel_lock);
        bool cancelled = active_cancelled;
        active_child = 0;
        pthread_mutex_unlock(&cancel_lock);
        if (cancelled) {
            status = MIME_HC_STATUS_CANCELLED;
        } else if (received) {
            status = reply.status;
            if (status == MIME_HC_STATUS_OK)
                *value = reply.value;
        } else if (kill(child, SIGKILL) && errno != ESRCH) {
            mime_warn("cannot terminate TPM request: %s", strerror(errno));
        }
        /* A reply follows device close. Allow the completed child to exit
         * within the remaining budget so sequential queries can proceed. */
        while (!reap_child() && received && !cancelled && mime_now_ns() < deadline)
            usleep(1000);
    }
    close(channel[0]);
    return status;
}
#endif

uint64_t mime_tpm_property(uint64_t property, uint64_t owner, uint64_t request, uint64_t *value)
{
#ifdef __linux__
    const char *setting = getenv("MIME_TPM_HARDWARE");
    if (!property) {
        *value = setting && !strcmp(setting, "1");
        return MIME_HC_STATUS_OK;
    }
    if (!setting || strcmp(setting, "1"))
        return MIME_HC_STATUS_UNSUPPORTED;
    if (property == MIME_TPM_CANCEL_PROPERTY)
        return cancel_query(owner, request);
    if (property < 0x100 || property >= 0x200)
        return MIME_HC_STATUS_INVALID;
    if (pthread_mutex_trylock(&tpm_mutex))
        return MIME_HC_STATUS_BUSY;
    uint64_t status = broker_query((uint32_t)property, owner, request, value, query_child);
    pthread_mutex_unlock(&tpm_mutex);
    return status;
#else
    *value = 0;
    return property ? MIME_HC_STATUS_UNSUPPORTED : MIME_HC_STATUS_OK;
#endif
}
