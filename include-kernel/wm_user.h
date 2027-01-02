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

//wm_user.c - функции Ring 3 оконной подсистемы (по образцу drv_user.c):
//
//SYS_WM_IOCTL (83): Реестр оконного менеджера и операции над терминалами окон.
//WM - единственный хозяин экрана в делегированном режиме:

//SYS_PROC (84):
//Список/информация/kill/killtree процессов с политикой Unix DAC:
//su видит и убивает всех (включая ядерные задачи), обычный юзер - только свои.
//UID_NOBODY не видит никого, idle (pid 0) не убивается никогда.

#ifndef WM_USER_H
#define WM_USER_H

#include <stdint.h>
#include <stdbool.h>

struct regs;
typedef struct task task_t;
typedef struct tty tty_t;

//Инициализация реестра (сброс, вызывается из drivers_init() рядом с drv_user_init)
void wm_user_init(void);

//Делегированный режим: Экран принадлежит процессу-WM.
//true = вызывающему запрещен прямой вывод в framebuffer (SYS_FB_BLIT, SYS_FILL_SCREEN,
//SYS_DRAW_STRING, SYS_DRAW_CHAR, SYS_SCROLL_RECT, SYS_SET_WALLPAPER, SYS_CLEAR_TILE):
bool wm_fb_locked(void);

//Обработчики системных вызовов (регистрируются в syscalls_table_init)
void systemcall_wm_ioctl(struct regs *r);
void systemcall_proc(struct regs *r);

//Маршрутизация события клавиатуры:
//true = событие совпало с таблицей глобальных хоткеев WM и положено в ринг tty самого WM
//(вызывается из kconsole_kbd_pump)
bool wm_user_hotkey_route(uint32_t packed);

//Убийство задачи (SYS_PROC):
//state = TERMINATED + гашение cooked-редактора терминала задачи.
//Текущую задачу так не убивают - вызывающий сам делает exit (как SYS_EXIT)
void wm_user_kill_task(task_t *t);

//Смерть задачи (вызывается из cleanup_tasks для каждой убираемой задачи).
//Если умер зарегистрированный WM - выставляется запрос фоллбека:
//watchdog-поток (task.c) убьет процессы окон, закроет слоты, вернет
//консольный режим и пересоздаст shell из boot.cfg на tty 0
void wm_user_on_task_death(uint32_t pid);

//=== Разделяемая сетка терминала ===
//Сетка ячеек слота tty живет в непрерывном физическом блоке (заголовок + матрица):
//ядро пишет через identity-окно, WM читает через user-окно только для чтения
//(WM_TTY_SH_VA_BASE, см. userspace/include/wm_ioctl_op.h).
//Сбой выделения - сетка в kernel heap, заголовка нет (sh_va = 0), старый путь

//Зеркало версии изменений в заголовок слота (вызывается из tty_mark_dirty /
//tty_mark_dirty_all, у слота без разделяемой сетки - мгновенная отмена операции)
void wm_tty_sh_mark(tty_t *t);

//Освежить зеркала состояния всех слотов с разделяемой сеткой
//(таймер IRQ: курсор/цвета/геометрия/тик в заголовках, версию обновляет wm_tty_sh_mark на каждой отметке)
void wm_tty_sh_tick(void);

//Освободить разделяемую сетку слота (TTY_CLOSE / UNREGISTER / смерть WM:
//окно Ring 3 снимается у текущего WM, физические страницы возвращаются PMM)
void wm_tty_sh_release(uint32_t slot);

//=== Разделяемая мышь ===
//Страница состояния курсора (WM_OP_MOUSE_MAP):
//Ядро публикует x/y/buttons по тику таймера, WM читает без системных вызовов
//(WM_MOUSE_SH_VA_BASE, см. userspace/include/wm_ioctl_op.h).
//Страница не выделена - операция не совершается.

//Публикация состояния курсора в страницу (вызывается из schedule() сразу
//после опроса mouse.drv, физическую страницу выделяет WM_OP_MOUSE_MAP)
void wm_mouse_sh_publish(int32_t x, int32_t y, uint32_t buttons, uint32_t device_count);

//Учет нажатий левой кнопки для полей press_seq/press_x/press_y разделяемой
//страницы (вызывается из schedule() сразу после опроса mouse.drv):
//ABI v3 - по дельте накопительного счетчика нажатий драйвера
//(get_press_stats, счет на уровне пакетов: Переход виден и в пачке
//пакетов после спавна, клики короче тика не теряются).
//Старый драйвер - по переходу кнопки из отпущенной в нажатую на тиковом
//срезе, позиция курсора запоминается в момент учета (x/y).
void wm_mouse_note_buttons(int32_t x, int32_t y, uint32_t buttons);

//=== Разделяемая клавиатура WM ===
//Зеркало очереди клавиатуры tty самого WM (WM_OP_KBD_MAP):
//Ядро обновляет страницу при каждом изменении очереди (перекачка драйвер -> tty фокуса,
//хоткеи, чтение события WM'ом), WM читает press_count без syscall и зовет SYS_KBD_HIT
//только при press_count != 0.
//Страница не выделена или tty не принадлежит WM - операция не совершается.
void wm_kbd_sh_notify(tty_t *t);

//=== Разделяемая сводка GUI-слотов ===
//Структурный снимок множества GUI-слотов (WM_OP_STATE_MAP):
void wm_state_sh_publish(void);

//=== Запрос останова ===
//halt уперся в открытые файлы (HALT_ERR_OPEN_FILES) -
//зарезервированное событие WM_KBD_EV_SHUTDOWN уходит в очередь клавиатуры tty WM:
//WM закрывает свои файлы
void wm_user_shutdown_notify(void);

#endif
