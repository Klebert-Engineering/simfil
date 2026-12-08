#pragma once

// In the GNU/Linux Valgrind build, use libstdc++'s pthread init and destroy
// calls for std::mutex and std::shared_mutex. Helgrind needs these lifetime
// events when one lock's storage is later reused for another type of lock.
#define _GTHREAD_USE_MUTEX_INIT_FUNC
#include <pthread.h>
#undef PTHREAD_RWLOCK_INITIALIZER
