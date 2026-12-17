/* Uninstrumented terminal halt after the manager has been asked to stop. */
__attribute__((noreturn)) void guest_halt(void)
{
    for (;;) {
    }
}
