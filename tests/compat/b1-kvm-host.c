/* Host check: KVM prefault helper descriptor is closed and reset with the VM. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/kvm.h>
#include "../../host/linux/kvm.c"

void mime_log(MimeLogLevel level, const char *fmt, ...) { (void)level; (void)fmt; }
void mime_fs_close_all(MimeVm *vm) { (void)vm; }
void mime_bluetooth_close(MimeVm *vm) { (void)vm; }
void mime_net_close_all(void) {}
void mime_codec_close_all(void) {}
void mime_pci_destroy(MimeVm *vm) { (void)vm; }

static int open_vm(int kvm_fd)
{
    int vm_fd = (int)ioctl(kvm_fd, KVM_CREATE_VM, 0);
    assert(vm_fd >= 0);
    return vm_fd;
}

int main(void)
{
    int kvm_fd = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (kvm_fd < 0) {
        puts("b1-kvm-host: SKIP (no /dev/kvm)");
        return 0;
    }
    assert(ioctl(kvm_fd, KVM_GET_API_VERSION, 0) == KVM_API_VERSION);
    for (int round = 0; round < 2; round++) {
        MimeVm vm = {};
        vm.kvm_fd = -1; /* keep the outer kvm fd open across rounds */
        vm.vm_fd = open_vm(kvm_fd);
        vm.vcpu_count = 1;
        mime_kvm_prefault_open(&vm);
        int helper = g_prefault_fd;
        if (g_prefault_supported) {
            assert(helper >= 0);
            assert(fcntl(helper, F_GETFD) >= 0);
        } else {
            assert(helper == -1);
        }
        mime_vm_destroy(&vm);
        assert(g_prefault_fd == -1);
        assert(!g_prefault_supported);
        if (helper >= 0) {
            errno = 0;
            assert(fcntl(helper, F_GETFD) == -1 && errno == EBADF);
        }
    }
    {
        MimeVm vm = {};
        vm.vm_fd = open_vm(kvm_fd);
        vm.vcpu_count = 1;
        setenv("MIME_PIN_VCPUS", "1", 1);
        int exits = ioctl(vm.vm_fd, KVM_CHECK_EXTENSION, KVM_CAP_X86_DISABLE_EXITS);
        bool r = configure_disabled_exits(&vm, false);
        assert(!r);
        if (exits > 0) {
            bool mwait = configure_disabled_exits(&vm, (exits & KVM_X86_DISABLE_EXITS_MWAIT) != 0);
            assert(!mwait || (exits & KVM_X86_DISABLE_EXITS_MWAIT));
        }
        close(vm.vm_fd);
    }
    close(kvm_fd);
    puts("b1-kvm-host: PASS (prefault descriptor closed and cleared, disabled exits accepted)");
    return 0;
}
