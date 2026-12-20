#pragma once

// LwIP per-thread semaphore (ESP-IDF port, arch/sys_arch.h): made at the first socket call of a task and
// kept for the task's life. ProbeStubs.cpp allocates it as FreeRTOS does (internal RAM, whatever the
// malloc() policy); the mock HTTP layer asks for it at each request, as LwIP's netconn API does.

typedef void* sys_sem_t;
sys_sem_t* sys_thread_sem_get(void);
