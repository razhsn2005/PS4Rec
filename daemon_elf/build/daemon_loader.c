#include <stdint.h>

__asm__(
    ".section .text._start, \"ax\", @progbits\n"
    ".global _start\n"
    "_start:\n"
    "  jmp payload_main\n"
);

static inline int64_t ps4_syscall(int64_t num, int64_t a1, int64_t a2, int64_t a3, int64_t a4, int64_t a5, int64_t a6) {
    int64_t ret;
    register int64_t r10 __asm__("r10") = a4;
    register int64_t r8  __asm__("r8")  = a5;
    register int64_t r9  __asm__("r9")  = a6;
    __asm__ volatile(
        "syscall\n"
        "jnc 1f\n"
        "neg %%rax\n"
        "1:\n"
        : "=a"(ret)
        : "a"(num), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8), "r"(r9)
        : "rcx", "r11", "memory"
    );
    return ret;
}

void payload_main(void *args) {
    (void)args;
    const char path[] = "/data/GoldHEN/plugins/usb_recorder_daemon.prx";
    const char sym[]  = "plugin_load";
    int32_t handle = (int32_t)ps4_syscall(594, (int64_t)path, 0, 0, 0, 0, 0); /* sys_dynlib_load_prx */
    if (handle > 0) {
        void *fn = 0;
        if (ps4_syscall(591, handle, (int64_t)sym, (int64_t)&fn, 0, 0, 0) == 0 && fn) { /* sys_dynlib_dlsym */
            ((int32_t (*)(int32_t, const char **))fn)(0, 0);
        }
    }
}
