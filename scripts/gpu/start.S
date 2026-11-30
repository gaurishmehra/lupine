/* Entry point for Android-linked binaries we build ourselves.
 *
 * There is no NDK on this machine and no crt on the device, so we hand the
 * initial stack to bionic's exported __libc_init and let it finish setting up
 * TLS, stdio and malloc before it calls our main.
 *
 * x3 (structors) must NOT be NULL: __libc_init does `ldr x1, [x3, #16]`
 * unconditionally. A zeroed block means "no preinit/init/fini arrays".
 */
    .text
    .globl _start
    .type _start, %function
_start:
    mov  x0, sp              /* raw_args: argc at the initial stack pointer */
    mov  x1, xzr             /* onexit */
    adrp x2, probe_main
    add  x2, x2, :lo12:probe_main
    adrp x3, structors
    add  x3, x3, :lo12:structors
    bl   __libc_init
1:  b    1b
    .size _start, . - _start

    .bss
    .align 3
    .type structors, %object
structors:
    .zero 40
    .size structors, . - structors
