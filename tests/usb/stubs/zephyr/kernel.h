#ifndef TEST_KERNEL_H
#define TEST_KERNEL_H
#include <stdint.h>
#include <pthread.h>
struct k_spinlock { int unused; };
typedef int k_spinlock_key_t;
k_spinlock_key_t k_spin_lock(struct k_spinlock *lock);
void k_spin_unlock(struct k_spinlock *lock, k_spinlock_key_t key);
struct k_work { void (*handler)(struct k_work *); };
struct k_work_delayable { struct k_work work; };
#define K_WORK_DELAYABLE_DEFINE(name, fn) struct k_work_delayable name = {{fn}}
#define K_MSEC(n) (n)
#define K_NO_WAIT 0
int k_work_reschedule(struct k_work_delayable *work, int delay);
#endif
