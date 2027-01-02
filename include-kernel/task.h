/*
 * Copyright (C) 2012-2026 SefetOS by Dmitry H
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef TASK_H
#define TASK_H

#include <stdint.h>
#include "isr.h"
#include "vmm.h"
#include "vfs.h"


#define TASK_NORMAL 0
#define TASK_DRIVER 1

#define MAX_PROCESS_FDS 16

//Kernel stack задачи:
//KERNEL_STACK_PAGES страниц.

#define KERNEL_STACK_PAGES 4

//User stack:
//Единая точка входа для create_user_stack() и лимитов кучи Ring 3
//(systemcall_alloc_page / systemcall_sbrk / systemcall_free_page).

#define USER_STACK_VA_TOP    0x80000000u
#define USER_STACK_PAGES     64u
#define USER_STACK_VA_FLOOR  (USER_STACK_VA_TOP - USER_STACK_PAGES * PAGE_SIZE)

//База пользовательских процессов (flat-бинарники и PIE-ELF).
//База поднята выше всего видео-окна:
//LFB при максимальном режиме 1280x1024x16 кончается на 0x40A80000, образ процесса ограничен 1 МБ,
//куча Ring 3 начинается на 0x50000000 - 0x48000000
#define USER_VA_BASE         0x48000000u

//Состояния
#define TASK_RUNNING  0
#define TASK_READY    1
#define TASK_BLOCKED  2
#define TASK_TERMINATED 3
#define TASK_IDLE 4

//Атомарность операций с кольцом задач (ready_queue).
//Модификация кольца (вставка create_task, вырезание + kfree в cleanup_tasks)
//выполняется и в контексте IRQ0 (IF=0), и из syscall-контекста (sys_yield, IF=1).
//Обходы кольца в syscall-контексте (PROC_OP_LIST, killtree, wait_pid, WM_OP_TTY_CLOSE, поиск по pid)
//прерываются IRQ0 посреди обхода:
//Задача вырезается и освобождается, обход читает освобожденную память (use-after-free)
//или теряет часть кольца
#define TASK_RING_SAVE(eFl_) \
    __asm__ __volatile__("pushfl; popl %0; cli" : "=r"(eFl_) :: "memory")
#define TASK_RING_RESTORE(eFl_) \
    __asm__ __volatile__("pushl %0; popfl" : : "r"(eFl_) : "memory")

#define PATH_LEN_MAX 4096

//uid задачи, не прошедшей вход в систему.
//Значение согласовано с FS_UID_NOBODY из drv_format.h (ABI драйверов ФС)
#define UID_NOBODY 0xFFFFu

extern int shedule_count;
extern int ready_queue_count;

//Переключение контекста (из switch.asm)
extern void switch_task(uint32_t new_esp);

//Структура задачи
typedef struct task
{

    uint32_t pid;

    uint32_t state;

    uint32_t type;

    uint32_t parameter;

    struct task *next;

    page_directory_t *page_dir;

    uint32_t page_dir_phys;

    uint32_t esp;

    uint32_t user_stack;
    uint32_t user_stack_phys;

    uint32_t kernel_stack;
    uint32_t kernel_stack_phys;

    uint32_t heap_next;

    vm_page_t *vm_pages;

    uint32_t wait_reason;

    //Креды процесса (Unix DAC).
    //uid/gid/su должны идти подряд  - vfs_get_current_cred() отдаёт их ФС-драйверам
    //одним указателем (fs_cred_t*)
    //UID_NOBODY (0xFFFF) = задача ещё не прошла вход в систему (login)
    uint32_t uid;
    uint32_t gid;
    uint32_t su;      //1 = член группы superuser: проверки прав пропускаются

    //=== Оконный фундамент: Родственные связи  процессов и терминал ===
    //ppid: PID родительской задачи (0 = порождена ядром: init-поток, драйверы).
    //Заполняется task_spawn_*/create_task, на нем строится killtree
    uint32_t ppid;
    //Имя образа: Первый токен cmdline или basename пути, до 15 символов.
    //Для списка процессов (этап SYS_PROC)
    char     name[16];
    //Управляющий терминал: Индекс в tty_terminals. fd 0/1/2, ANSI, геометрия
    //и курсор консоли для задачи резолвятся в этот терминал, а не в глобальный
    //current_tty. Наследуется от родителя при spawn (вся иерархия окна
    //работает в одном терминале)
    uint32_t tty_id;

    uint32_t tty_flags;

    //Локальная таблица дескрипторов процесса (потоки)
    int fds[MAX_PROCESS_FDS];

    char cwd[PATH_LEN_MAX];

} task_t;

extern task_t *ready_queue;
extern task_t *current_task;

//Счетчик задач в состоянии TASK_TERMINATED, еще не собранных cleanup_tasks.
//cleanup_tasks зовется из schedule() на каждый тик таймера
extern volatile uint32_t task_dead_count;

//Пометить задачу мертвой - единая точка инкремента счетчика.
//Сначала счетчик, потом state - IRQ0 между строками увидит
//лишний проход, но не пропуск задачи
static inline void task_mark_dead(task_t *t)
{
    if (!t || t->state == TASK_TERMINATED) return;
    task_dead_count++;
    t->state = TASK_TERMINATED;
}

struct regs;

//Инициализация планировщика
void init_tasking(void);

//Загрузка пользовательской программы из массива uint8_t *program
void load_user_program(task_t *task,uint32_t virt_addr,uint8_t *program,uint32_t size);

//Планировщик (вызывается из обработчика таймера)
void schedule(struct regs *r);

//Создание новой задачи (entry = адрес функции или машинного кода)
task_t* create_task(uint32_t entry);

//Функция подготовки стека
void prepare_task_stack(task_t *task, uint32_t entry);

//Функция переключения контекста (внешняя, из switch.asm)
void switch_task(uint32_t new_esp);

//Сборщик мусора. Очищает стек от задачи, у которой task->state == TASK_TERMINATED и убирает ее из списка задач
void cleanup_tasks(void);

static uint32_t create_user_stack(task_t *task);

task_t* get_first_task(void);

int user_task_count(void);

//Менеджер страниц виртуальной памяти процесса
int vm_page_add(task_t *task,uint32_t virt,uint32_t phys,uint32_t flags);
int vm_page_remove(task_t *task,uint32_t virt);
void vm_pages_free_all(task_t *task);

//асинхронный запуск процессов
task_t* task_spawn_builtin(uint32_t entry_virt, uint8_t *program_code, uint32_t program_size, const char *cmdline);
task_t* task_spawn_from_file(const char *path, uint32_t entry_virt, const char *cmdline);
task_t* task_spawn_elf(const char *path, uint8_t *elf_image, uint32_t size, const char *cmdline);

//Распространить только что созданный kernel-PDE во все user-PD из ready_queue
void task_mirror_kernel_pde(uint32_t pd_index);

//Реализуется в task.c. Распространить PTE из critical PDE во все user-PD, у которых в этом PDE свежая копия PT
void task_propagate_kernel_pte(uint32_t pd_index, uint32_t pt_index, uint32_t pte_val);

//Запрос фоллбека оконной подсистемы:
//Умер зарегистрированный WM (выставляет wm_user_on_task_death из cleanup_tasks, обрабатывает
//session_watchdog_thread)
extern volatile int kernel_wm_respawn_req;

task_t* create_kernel_thread(uint32_t entry_virt);
void kernel_init_thread(void);

#endif
