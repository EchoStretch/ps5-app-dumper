/* Adds a program id to the kernel's execute-only exemption list and takes it
   off again. Refuses whenever the list does not look exactly as expected. */
#pragma once
#define XOLIST_OFF 0x20a4690ul
#define XOLIST_MAX 200

/* the number of ids, or -1 if this is not the list */
static int xolist_count(void) {
    intptr_t l = KERNEL_ADDRESS_DATA_BASE + XOLIST_OFF;
    uint32_t n = 0;
    uint64_t id;
    if (kernel_copyout(l, &n, 4) || !n || n >= XOLIST_MAX) return -1;
    for (uint32_t i = 0; i < n; i++)
        if (kernel_copyout(l + 8 + i * 8, &id, 8) || (id >> 60) != 4) return -1;
    if (kernel_copyout(l + 8 + n * 8, &id, 8) || id) return -1;     /* the free slot */
    return (int)n;
}

/* the id goes in before the count covers it, so nobody sees a half-made entry */
static int xolist_add(uint64_t id, int *slot) {
    intptr_t l = KERNEL_ADDRESS_DATA_BASE + XOLIST_OFF;
    int n = xolist_count();
    uint64_t v = 0;
    if (n < 0 || (id >> 60) != 4) return -1;
    for (int i = 0; i < n; i++)
        if (kernel_copyout(l + 8 + i * 8, &v, 8) || v == id) return -1;
    if (kernel_copyin(&id, l + 8 + n * 8, 8)) return -1;
    if (kernel_copyout(l + 8 + n * 8, &v, 8) || v != id) return -1;
    uint32_t more = n + 1;
    if (kernel_copyin(&more, l, 4)) return -1;
    *slot = n;
    return xolist_count() == n + 1 ? 0 : -1;
}

/* only undoes what xolist_add did, and only while it is still the last entry */
static int xolist_remove(uint64_t id, int slot) {
    intptr_t l = KERNEL_ADDRESS_DATA_BASE + XOLIST_OFF;
    uint64_t v = 0, zero = 0;
    uint32_t n = slot;
    if (xolist_count() != slot + 1 || kernel_copyout(l + 8 + slot * 8, &v, 8) || v != id) return -1;
    if (kernel_copyin(&n, l, 4) || kernel_copyin(&zero, l + 8 + slot * 8, 8)) return -1;
    return xolist_count() == slot ? 0 : -1;
}
