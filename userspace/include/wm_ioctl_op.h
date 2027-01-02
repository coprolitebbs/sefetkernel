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

#ifndef WM_IOCTL_OP_H
#define WM_IOCTL_OP_H

//оп-коды SYS_WM_IOCTL (ebx):
#define WM_OP_REGISTER      1    //Зарегистрировать вызывающего как WM: Делегированный режим включен.
                                 //Требует залогиненной задачи.
                                 //Повторная регистрация - WM_ERR_STATE
#define WM_OP_UNREGISTER    2    //Снять регистрацию: Все открытые слоты окон закрываются,
                                 //фокус -> 0, делегированный режим выключен
#define WM_OP_TTY_OPEN      3    //Открыть терминал окна:
                                 //uarg = wm_tty_arg_t. tty_id = WM_TTY_AUTO -
                                 //выбрать нижний свободный слот 1..N-1, иначе конкретный слот.
                                 //cols/rows - размер консоли окна в знакоместах (0 = вся сетка
                                 //CONSOLE_COLS x CONSOLE_ROWS): Приложения окна видят эту геометрию
                                 //через SYS_GET_CONSOLE_GEOMETRY, вывод/скролл ядра идут в этих границах.
                                 //Сетка выделяется лениво, состояние сбрасывается. -> eax = tty_id
#define WM_OP_TTY_CLOSE     4    //Закрыть слот окна:
                                 //uarg = wm_tty_arg_t. Ядро отказывает (WM_ERR_BUSY), пока на
                                 //терминале живы процессы - сначала killtree
#define WM_OP_TTY_SET_FOCUS 5    //Фокус ввода: uarg = wm_tty_arg_t (слот окна или 0)
#define WM_OP_HOTKEY_SET    6    //Таблица глобальных хоткеев WM: uarg = wm_hotkey_arg_t.
                                 //Совпавшее событие клавиатуры ядро кладет в кольцо tty самого WM
                                 //(смысл комбинаций ядро не знает, только сравнивает packed-события)
#define WM_OP_TTY_BLIT      7    //Растеризация ячеек сетки в пиксели экрана: uarg = wm_blit_arg_t.
                                 //Ядро рисует регион [row..row+rows) x [col..col+cols) в (x,y) шрифтом
                                 //терминала, ячейки с прозрачным bg возвращают обои (clear_tile),
                                 //без обоев заливаются fill_color
#define WM_OP_TTY_QUERY     8    //Состояние терминала: uarg = wm_tty_info_t (in: tty_id, reset_bbox.
                                 //Выход: Геометрия, курсор, версия и прямоугольник перерисовки).
                                 //Разделяемая сетка: в arg'е также
                                 //sh_va - база окна заголовка+сетки в Ring 3, при sh_va != 0 WM
                                 //читает ячейки и курсор напрямую, QUERY - при изменениях
#define WM_OP_TTY_GET_CELLS 9    //Копия ячеек сетки наружу: uarg = wm_cells_arg_t (для собственной
                                 //растеризации WM. Осталась для старых WM и как фолбэк,
                                 //если разделяемую сетку выделить не удалось - sh_va = 0.
                                 //Ячейка = wm_cell_t, раскладка как console_cell_t)
#define WM_OP_TTY_SPAWN     10   //Запуск процесса в терминале окна: uarg = wm_spawn_arg_t.
                                 //Дочерняя задача получает tty_id окна (обычный spawn наследует tty
                                 //спавнера - WM сидит в tty 0). -> eax = pid или WM_ERR_*
#define WM_OP_QUERY         11   //Состояние подсистемы, доступно всем процессам (и до регистрации):
                                 //eax = 1 - WM зарегистрирован, экран в делегированном режиме
                                 //(прямые fb-сисколлы чужим процессам запрещены), 0 - экран свободен

//=== GUI-слоты: Канал канвасов "клиент -> WM" ===
//Клиент (любая залогиненная задача) рисует окно в собственный канвас и выкладывает
//его в ядерный буфер GUI-слота (WM_OP_WIN_PUT).
//Ядро помечает слот измененным (генерация + bbox).
//WM находит слоты через WM_OP_WIN_QUERY, забирает пиксели
//(WM_OP_WIN_GET) и композирует как обычные окна (декор рисует WM, клиент - клиентскую область).
//События (мышь в координатах контента, фокус) WM кладет в кольцо слота
//(WM_OP_WIN_PUSH_EVENTS), клиент читает (WM_OP_WIN_GET_EVENTS).
#define WM_OP_WIN_OPEN       12  //Открыть GUI-слот: uarg = wm_win_open_arg_t.
                                 //Доступно любой залогиненной задаче (не только WM),
                                 //требует зарегистрированного WM (иначе WM_ERR_STATE).
                                 //Ядро выделяет буфер w*h*cpp (native формат экрана).
                                 //-> eax = win_id (1..WM_GUI_MAX) или WM_ERR_*
#define WM_OP_WIN_CLOSE      13  //Закрыть GUI-слот: uarg = wm_win_pix_arg_t (нужен только win_id).
                                 //Владелец или WM. Буфер освобождается (при смерти владельца
                                 //слоты закрываются сами)
#define WM_OP_WIN_PUT        14  //Выложить регион канваса в слот: uarg = wm_win_pix_arg_t.
                                 //Только владелец. Построчная копия из Ring 3 буфера клиента.
                                 //Слот с разделяемым канвасом
#define WM_OP_WIN_GET        15  //Копия региона слота наружу: uarg = wm_win_pix_arg_t.
                                 //Только WM (композинг).
#define WM_OP_WIN_QUERY      16  //Состояние GUI-слота: uarg = wm_win_info_arg_t.
                                 //Доступно всем залогиненным задачам, reset_bbox - только WM
#define WM_OP_WIN_PUSH_EVENTS 17 //События окна в кольцо слота: uarg = wm_win_ev_arg_t.
                                 //Только WM, при переполнении кольца лишние отбрасываются
#define WM_OP_WIN_GET_EVENTS 18  //Чтение событий окна из кольца: uarg = wm_win_ev_arg_t.
                                 //Только владелец. -> eax = сколько событий прочитано
#define WM_OP_WIN_RESIZE     19  //Изменить размер контента GUI-слота: uarg = wm_win_resize_arg_t.
                                 //Только WM (live-ресайз курсором). Ядро перевыделяет буфер,
                                 //копирует пересечение (верх-лево), версия++, bbox = весь контент.
                                 //Клиент узнает новый размер через WIN_QUERY
#define WM_OP_TTY_RESIZE     20  //Изменить размер консоли терминала окна: uarg = wm_tty_arg_t
                                 //(tty_id, cols, rows). Только WM. Матрица всегда
                                 //CONSOLE_COLS x CONSOLE_ROWS - меняется только видимый размер:
                                 //курсор/cooked-состояние клампятся, вся сетка помечается как dirty.
                                 //Приложения видят новую геометрию через SYS_GET_CONSOLE_GEOMETRY
#define WM_OP_WIN_SCAN       21  //Сводка всех GUI-слотов одним вызовом: uarg = wm_win_scan_arg_t.
                                 //Только WM.
#define WM_OP_FB_MAP         22  //Прямой LFB WM: uarg = wm_fb_map_arg_t.
                                 //Только WM. Ядро замапливает видеопамять текущего
                                 //графического режима в каталог WM (WM_FB_VA_BASE),
                                 //WM композитит в LFB сам - ядро перестает копировать
                                 //пиксели SYS_FB_BLIT'ом на каждый кадр.
                                 //Повторный вызов переотображает под текущий режим (смена разрешения).
                                 //Операция не обязана удаваться: va = 0 - WM рисует через
                                 //SYS_FB_BLIT
#define WM_OP_MOUSE_MAP     23  //Разделяемая мышь: uarg = wm_mouse_map_arg_t.
                                 //Только WM. Ядро отображает страницу состояния курсора
                                 //в каталог WM (WM_MOUSE_SH_VA_BASE, только чтение) и
                                 //публикует в нее x/y/buttons по тику таймера - WM
                                 //перестает опрашивать мышь SYS_MOUSE_POLL'ом на
                                 //каждый кадр (0 syscall на ввод).
                                 //Операция не обязана удаваться: sh_va = 0 - WM
                                 //опрашивает мышь SYS_MOUSE_POLL'ом
#define WM_OP_KBD_MAP      24  //Разделяемая клавиатура WM: uarg = wm_kbd_map_arg_t.
                                 //Только WM. Ядро отображает страницу-зеркало очереди
                                 //клавиатуры tty самого WM (WM_KBD_SH_VA_BASE, только
                                 //чтение) и обновляет ее при каждом изменении очереди:
                                 //число событий нажатия, голова/хвост - WM перестает
                                 //звать SYS_KBD_HIT на каждый проход главного цикла
                                 //(0 syscall на тишине). Операция не обязана удаваться:
                                 //sh_va = 0 - WM опрашивает SYS_KBD_HIT'ом
#define WM_OP_STATE_MAP    25  //Сводка множества GUI-слотов без syscall: uarg = wm_state_map_arg_t.
                                 //Только WM. Страница-зеркало структурного состояния
                                 //слотов, ядро обновляет ее при каждом
                                 //изменении слота. WM опрашивает страницу каждый проход
                                 //и зовет WIN_SCAN только когда версия изменилась
                                 //(или среди открытых слотов есть legacy с ядерным
                                 //буфером - их контент виден только через WIN_SCAN).
                                 //sh_va = 0 - WM опрашивает WIN_SCAN'ом

//Зарезервированное событие в очереди клавиатуры WM:
//Запрос останова.
#define WM_KBD_EV_SHUTDOWN_SC  0xFEu
#define WM_KBD_EV_SHUTDOWN     (WM_KBD_EV_SHUTDOWN_SC | (1u << 8))

#define WM_MOUSE_SH_MAGIC      0x4D4F5553u   //'MOUS' - магия заголовка
#define WM_MOUSE_SH_VA_BASE    0x4BF00000u   //Страница между окном LFB WM
                                              //(0x4B000000, максимум 0x4B800000)
                                              //и окном GUI-слотов (0x4C000000)


//коды возврата SYS_WM_IOCTL / SYS_PROC
#define WM_OK            0
#define WM_ERR_BADARG   -1    //плохой uarg/указатель/диапазон
#define WM_ERR_PERM     -2    //нет прав (не залогинен, чужой объект)
#define WM_ERR_STATE    -3    //не зарегистрирован / уже зарегистрирован / слот занят
#define WM_ERR_NOMEM    -4    //не хватило памяти под сетку ячеек
#define WM_ERR_BUSY     -5    //на терминале живые процессы (TTY_CLOSE)

#define WM_TTY_AUTO      0xFFFFFFFFu   //WM_OP_TTY_OPEN: Выбрать свободный слот автоматически
#define WM_HOTKEY_MAX    8             //Размер таблицы глобальных хоткеев WM
#define WM_CELL_TRANSPARENT 0xFFFFFFFFu //bg ячейки "без заливки"

//=== GUI-слоты: Константы ===
#define WM_GUI_MAX       8             //Максимум GUI-окон в системе
//Лимит пикселей контента одного окна: Полный экран 1024x768 - развернутое
//GUI-окно получает контент размером со весь экран (буфер слота до
//786432*cpp = 3МБ при 32bpp, столько же в Ring 3 у клиента)
#define WM_GUI_MAX_PIX   (1024u * 768u)
#define WM_GUI_EV_RING   64            //Емкость кольца событий окна

//=== GUI-слоты: Разделяемый канвас ===
//Слот с разделяемым канвасом живет в фиксированном окне виртуальных адресов,
//одинаковом для клиента и WM (каждая задача мапит его в своем каталоге).
//Ядро выделяет физические страницы (заголовок + канвас) и мапит их обеим сторонам.
//Контент никто не копирует через syscall:
//Клиент пишет пиксели и bbox сам, WM читает их напрямую, события ходят через ринг в заголовке.
//Ядро остается только механизмом (выделить/отобразить/освободить) и обслуживает
//ядерный буфер (фолбэк) через свои копии WIN_PUT/WIN_GET/PUSH/GET_EVENTS.
#define WM_GUI_SH_MAGIC     0x53554947u   //'GUIS' - магия заголовка слота
#define WM_GUI_SH_VA_BASE   0x4C000000u   //База окна слотов в Ring 3
                                          //(между образом задачи и кучей
                                          //0x50000000, свободно у всех задач)
#define WM_GUI_SH_SLOT_STEP 0x800000u     //8 МБ VA на слот: заголовок + канвас
                                          //(до 3МБ) + буфер ресайза (до 3МБ)
#define WM_GUI_SH_PAGE      4096u
#define WM_GUI_SH_CANVAS_OFF 4096u        //Канвас внутри окна слота
#define WM_GUI_SH_TEMP_OFF  (WM_GUI_SH_CANVAS_OFF + \
                             (WM_GUI_MAX_PIX * 4 / WM_GUI_SH_PAGE) * WM_GUI_SH_PAGE)
                                          //Буфер ресайза (маппится только WM)
#define WM_GUI_MAX_FRAMES   (WM_GUI_MAX_PIX * 4 / WM_GUI_SH_PAGE)  //768

//=== Прямой LFB WM ===
//Видеопамять отображается в каталог WM одним окном VA (физика == виртуальность у LFB в SefetOS).
//База - между образом задачи (USER_VA_BASE + 1 МБ) и окном GUI-слотов (WM_GUI_SH_VA_BASE):
//8 МБ окна хватает на любой режим (1280x1024x32 = 5 МБ),
//маппится только реально нужное число страниц
#define WM_FB_VA_BASE       0x4B000000u


//Упаковка события окна (32 бита): type в битах 30..31.
//MOUSE: биты 0..9 - x контента + 512 (диапазон -512..511), биты 10..19 - y + 512,
//       биты 20..22 - кнопки (бит0 left, бит1 right, бит2 middle)
//FOCUS: биты 0..0 - 1 = окно получило фокус, 0 = потеряло
#define WM_GUI_EV_TYPE_MOUSE   0x00000000u
#define WM_GUI_EV_TYPE_FOCUS   0x40000000u
#define WM_GUI_EV_TYPE_MASK    0xC0000000u
#define WM_GUI_EV_X_OFF        512
#define WM_GUI_EV_COORD_MASK   0x3FFu
#define WM_GUI_EV_BTN_SHIFT    20
#define WM_GUI_EV_BTN_MASK     0x7u


#define WM_TTY_SH_MAGIC      0x53545953u   //'SYST' - магия заголовка сетки
#define WM_TTY_SH_VA_BASE    0x4A000000u   //База окна сеток в Ring 3 WM
                                           //(между образом задачи (0x48000000)
                                           //и окном GUI-слотов (0x4C000000))
#define WM_TTY_SH_SLOT_STEP  0x100000u     //1 МБ VA на слот: заголовок + матрица
                                           //(CONSOLE_COLS x CONSOLE_ROWS x 12 Б
                                           //<= 144 КБ + запас под рост сетки)
#define WM_TTY_SH_PAGE       4096u         //Размер заголовка (страница 0 окна слота),
                                           //ячейки - на sh_va + WM_TTY_SH_PAGE
#define WM_STATE_SH_MAGIC     0x53544154u   //'STAT' - магия заголовка
#define WM_STATE_SH_VA_BASE   0x4BD00000u   //Страница между окном LFB WM
                                             //(кончается 0x4B800000),
                                             //клавиатурой (0x4BE00000)
                                             //и мышью (0x4BF00000)

//Заголовок GUI-слота в разделяемой памяти (страница 0 окна слота).
//Дисциплина доступа без блокировок (один писатель на поле):
//- w/h/cpp/ev_head/ev[] пишет WM (или ядро за него), bbox/dirty_generation -
//  владелец (клиент или ядро за него).
//- порядок обновления канваса: Сначала пиксели, затем bbox, последним
//  dirty_generation (seqlock-чтение: WM сравнивает версию до/после bbox).
//- кольцо событий: head - курсор записи (WM), tail - чтения (клиент),
//  переполнение отбрасывает новые события, как в ядерной версии
typedef struct
{
    uint32_t magic;                    //WM_GUI_SH_MAGIC
    uint32_t w, h, cpp;                //размер контента и формат
    uint32_t dirty_generation;         //растет при каждом изменении канваса
    uint32_t bbox_x, bbox_y, bbox_w, bbox_h;   //прямоугольник перерисовки
    uint32_t ev_head;
    uint32_t ev_tail;
    uint32_t ev[WM_GUI_EV_RING];
} wm_gui_shdr_t;



//Ячейка сетки терминала (ABI-копия console_cell_t из include-kernel/kconsole.h)
typedef struct
{
    uint32_t codepoint;      //Unicode codepoint, ' ' или 0 = пусто
    uint32_t color;
    uint32_t bg;             //WM_CELL_TRANSPARENT = прозрачно, иначе заливка
} wm_cell_t;

typedef struct
{
    uint32_t tty_id;
    //WM_OP_TTY_OPEN: Размер консоли окна в знакоместах (0 = вся сетка).
    //Остальные операции поля не читают
    uint32_t cols;
    uint32_t rows;
} wm_tty_arg_t;

typedef struct
{
    uint32_t count;                        //0 = очистить таблицу
    uint32_t events[WM_HOTKEY_MAX];        //packed-события scancode | type<<8 (только нажатия)
} wm_hotkey_arg_t;

typedef struct
{
    uint32_t tty_id;
    uint32_t row, col, rows, cols;         //регион сетки
    uint32_t x, y;                         //пиксельные координаты на экране
    uint32_t fill_color;                   //заливка ячеек с прозрачным bg
} wm_blit_arg_t;

typedef struct
{
    //in:
    uint32_t tty_id;
    uint32_t reset_bbox;                   //1 = после чтения сбросить прямоугольник перерисовки
    //out:
    uint32_t state;                        //1 = слот открыт
    uint32_t cols, rows;                   //знакомест
    uint32_t cell_w, cell_h;               //пикселей на ячейку
    uint32_t cursor_col, cursor_row;       //позиция текстового курсора (ячейки)
    uint32_t cursor_code;                  //глиф курсора (кодпойнт)
    uint32_t cursor_period;                //период мигания в тиках
    uint32_t tick_count;                   //текущий тик системы (фаза мигания = tick/period)
    uint32_t dirty_generation;             //версия изменений (растет при каждой правке сетки)
    uint32_t bbox_row, bbox_col;           //прямоугольник перерисовки (0 строк, если пусто)
    uint32_t bbox_rows, bbox_cols;
    uint32_t fgcolor, bgcolor;             //текущие SGR-цвета терминала
    uint32_t kernel_line_active;           //идет cooked-набор строки (курсор ядра)
    uint32_t line_edit_active;             //курсор ведет редактор Ring 3 (Сехмет)
    uint32_t sh_va;                        //разделяемая сетка: База окна заголовка+сетки
                                           //в Ring 3 (заголовок wm_tty_shdr_t, ячейки на +PAGE).
                                           //0 - ядерная сетка (kernel heap / слот 0),
                                           //ячейки - через TTY_GET_CELLS. WM - единственный читатель
} wm_tty_info_t;

//=== Разделяемая сетка терминала ===
//Сетка ячеек слота tty (WM_OP_TTY_OPEN) живет в непрерывном физическом блоке:
//страница 0 - заголовок wm_tty_shdr_t (зеркало состояния tty_t),
//страницы 1..N - сама матрица (раскладка console_cell_t, строка - stride ячеек).
//Ядро - единственный писатель (ячейки из тракт SYS_WRITE, заголовок - зеркало состояния):
//Доступ через identity-окно (VA == PA).
//WM читает через user-окно WM_TTY_SH_VA_BASE, замапленное ядром при TTY_OPEN только
//для чтения в каталог WM.
//Версия в заголовке растет синхронно с tty_t (tty_mark_dirty),
//курсор/цвета/геометрия освежаются по тику таймера и перед ответом TTY_QUERY.
//WM вызывает TTY_QUERY только при смене версии (bbox/свежие значения)
//Выделить блок не удалось - сетка в kernel heap, заголовка нет (sh_va = 0),
//WM работает через TTY_QUERY/TTY_GET_CELLS.


//Заголовок разделяемой сетки (страница 0 окна слота).
//Схема доступа: Пишет только ядро (WM - только для чтения),
//dirty_generation пишется последним (одиночное uint32 - атомарно,
//WM сравнивает его с обработанным значением, пары полей могут рваться на середине освежения
//зеркала - это косметика следующего тика/запроса)
typedef struct
{
    uint32_t magic;                        //WM_TTY_SH_MAGIC
    uint32_t stride;                       //шаг строки ячеек (= CONSOLE_COLS ядра)
    uint32_t cols, rows;                   //видимая геометрия консоли окна
    uint32_t cell_w, cell_h;               //пикселей на ячейку
    uint32_t cursor_col, cursor_row;       //позиция текстового курсора (ячейки)
    uint32_t cursor_code;                  //глиф курсора (кодпойнт)
    uint32_t cursor_period;                //период мигания в тиках
    uint32_t tick_count;                   //текущий тик системы (фаза мигания = tick/period)
    uint32_t fgcolor, bgcolor;             //текущие SGR-цвета терминала
    uint32_t kernel_line_active;           //идет cooked-набор строки (курсор ядра)
    uint32_t line_edit_active;             //курсор ведет редактор Ring 3 (Сехмет)
    uint32_t dirty_generation;             //растет при каждой правке сетки (пишется последним)
} wm_tty_shdr_t;

typedef struct
{
    uint32_t tty_id;
    uint32_t row, col, rows, cols;         //откуда копировать
    wm_cell_t *cells;                      //Ring 3 буфер (не менее rows*cols ячеек)
    uint32_t max_cells;
} wm_cells_arg_t;

typedef struct
{
    uint32_t tty_id;                       //терминал окна (должен быть открыт)
    const char *path;                      //программа (Ring 3 указатель)
    const char *cmdline;                   //argv или NULL (без перенаправлений >/<)
} wm_spawn_arg_t;

//=== GUI-слоты: Структуры аргументов ===

typedef struct
{
    //in:
    uint32_t w, h;                         //размер контента в пикселях (1..WM_GUI_MAX_PIX)
    const char *title;                     //заголовок окна (NULL = имя процесса)
    uint32_t want_sh;                      //1 = разделяемый канвас (пиксели и bbox -
                                           //напрямую в память слота, без WIN_PUT)
                                           //0 - ядерный буфер (фолбэк, если разделяемый
                                           //не выделился)
    //out:
    uint32_t win_id;                       //1..WM_GUI_MAX, 0 = отказ
    uint32_t cpp;                          //байт на пиксель буфера (native формат экрана)
    uint32_t sh_va;                        //разделяемый режим: база окна слота в Ring 3
                                           //(заголовок wm_gui_shdr_t, канвас на +4096),
                                           //ядерный буфер: 0
} wm_win_open_arg_t;

//PUT/GET пикселей и WIN_CLOSE (нужен только win_id)
typedef struct
{
    uint32_t win_id;
    uint32_t x, y, w, h;                   //регион контента (WIN_CLOSE не читает)
    uint32_t pitch;                        //pitch буфера Ring 3 в байтах (строки региона)
    void *pix;                             //PUT: источник, GET: приемник
} wm_win_pix_arg_t;

typedef struct
{
    uint32_t win_id;
    uint32_t w, h;                         //новый размер контента в пикселях
} wm_win_resize_arg_t;

typedef struct
{
    //in:
    uint32_t win_id;
    uint32_t reset_bbox;                   //1 = после чтения сбросить bbox (использует WM)
    //out:
    uint32_t state;                        //1 = слот открыт, 0 = нет такого/закрыт
    uint32_t w, h;                         //размер контента
    uint32_t cpp;
    uint32_t owner_pid;
    uint32_t owner_tty;                    //tty клиента (для фокуса клавиатуры)
    char     title[32];
    uint32_t dirty_generation;
    uint32_t bbox_x, bbox_y, bbox_w, bbox_h;
    uint32_t sh_va;                        //разделяемый режим: База окна слота в Ring 3
                                           //(0 - ядерный буфер). Заполняется для WM -
                                           //заголовок и канвас читает он
} wm_win_info_arg_t;

typedef struct
{
    uint32_t win_id;
    uint32_t count;                        //PUSH: сколько событий в events
    uint32_t max;                          //GET: емкость буфера (PUSH не читает)
    uint32_t *events;                      //PUSH: источник, GET: приемник
} wm_win_ev_arg_t;

//WM_OP_WIN_SCAN: Сводка GUI-слотов одним вызовом (только WM).
//Записи идут по слотам 1..WM_GUI_MAX (win[i] - слот win_id = i + 1),
//отсутствующие слоты отдаются записью с state = 0  - это "слота нет", окно закрывается
typedef struct
{
    uint32_t state;                        //1 = слот открыт, 0 = слота нет
    uint32_t w, h, cpp;                    //размер контента, байт на пиксель
    uint32_t owner_pid;
    uint32_t owner_tty;                    //tty клиента (для фокуса клавиатуры)
    uint32_t dirty_generation;
    uint32_t bbox_x, bbox_y, bbox_w, bbox_h;
} wm_win_scan_rec_t;

typedef struct
{
    //in:
    uint32_t reset_bbox;                   //1 = поглотить bbox всех открытых слотов после копирования
    //out:
    uint32_t count;                        //сколько записей заполнено (всегда WM_GUI_MAX)
    wm_win_scan_rec_t win[WM_GUI_MAX];     //win[i] - слот win_id = i + 1
} wm_win_scan_arg_t;

//WM_OP_FB_MAP: Прямой LFB в Ring 3 (только WM).
//Ядро мапит видеопамять текущего режима в каталог WM (база WM_FB_VA_BASE, длина pitch*h,
//округленная до страниц, LFB может быть невыровнен на страницу -
//сдвиг внутри первой страницы возвращается в va).
//pitch может быть больше w*cpp (xres_virtual шире видимого) - строки LFB адресуются pitch'ом.
//Повторный вызов переотображает окно под текущий режим (смена разрешения).
//va = 0 - отображения нет (графика недоступна, не хватило таблиц страниц):
//WM выводит регионы через SYS_FB_BLIT.
//Отображение живет до UNREGISTER/смерти WM (при смерти каталог задачи уничтожается вместе с ним)
typedef struct
{
    //out:
    uint32_t va;                           //база LFB в Ring 3 (0 = нет, фолбэк на SYS_FB_BLIT)
    uint32_t pitch;                        //длина строки LFB в байтах
    uint32_t w, h;                         //видимое разрешение
    uint32_t cpp;                          //байт на пиксель (native формат экрана)
} wm_fb_map_arg_t;

//=== Разделяемая мышь ===
//Состояние курсора публикуется ядром в одну разделяемую страницу:
//Ядро - единственный писатель (тик таймера, сразу после опроса mouse.drv в schedule()),
//WM читает через user-окно только для чтения - опрос мыши больше не syscall на каждый кадр.
//SYS_MOUSE_GET/POLL остались старым клиентам и как фолбэк (sh_va = 0).
//Принцип доступа - как у разделяемой сетки терминала:
//Поля состояния, dirty_generation обрабатывается последним.
//WM сравнивает версию до/после среза и перечитывает его при разрыве
//(тик посреди чтения Ring 3 - косметика следующего кадра)


//Заголовок страницы состояния мыши.
//Пишет только ядро (WM - только для чтения), dirty_generation пишется
//последним и растет только при изменении состояния
typedef struct
{
    uint32_t magic;                        //WM_MOUSE_SH_MAGIC
    uint32_t scr_w, scr_h;                 //границы курсора (на момент отображения)
    uint32_t x, y;                         //текущая позиция курсора (клампится драйвером)
    uint32_t buttons;                      //bit0 = left, bit1 = right, bit2 = middle
    uint32_t device_count;                 //провайдеры мыши (0 = мыши нет)
    uint32_t press_seq;                    //счетчик нажатий левой кнопки (переход 0 -> 1).
                                           //Ядро наращивает его по дельте накопительного
                                           //счетчика нажатий драйвера (ABI v3, счет на уровне
                                           //пакетов провайдера).
                                           //WM сравнивает срезы счетчика между кадрами и видит
                                           //нажатия, даже если опрашивает страницу реже,
                                           //чем ядро ее обновляет
    uint32_t press_x, press_y;             //позиция курсора в момент последнего нажатия.
                                           //Замеряется драйвером по пакету нажатия.
                                           //По ней ярлыки и заголовки окон проверяют попадание
    uint32_t press_tick;                   //Тик, в котором ядро учло последнее нажатие.
                                           //Окно двойного клика считается между тиками нажатий,
                                           //а не опросов страницы
    uint32_t tick_count;                   //тик последнего освежения (живость страницы)
    uint32_t dirty_generation;             //растет при изменении состояния (пишется последним)
} wm_mouse_shdr_t;

//WM_OP_MOUSE_MAP: Страница состояния мыши в Ring 3 (только WM).
//Страница выделяется при первом вызове и паркуется на время жизни системы (4 КБ, читатель только WM) -
//повторный вызов (новый WM после смены, повторная регистрация) удостоверяется,
//что окно отображено в каталоге текущего WM
typedef struct
{
    //out:
    uint32_t sh_va;                        //база страницы (0 = нет, фолбэк на SYS_MOUSE_POLL)
    uint32_t scr_w, scr_h;                 //видимое разрешение
} wm_mouse_map_arg_t;

//=== Разделяемая клавиатура WM ===
//Зеркало очереди клавиатуры tty самого WM в одной странице.
//Ядро - единственный писатель (обновляет при каждом изменении очереди:
//перекачка драйвер -> tty фокуса, хоткеи, чтение события WM'ом),
//WM читает напрямую (WM_KBD_SH_VA_BASE, только чтение) и зовет
//SYS_KBD_HIT/SYS_KBD_GET только когда press_count != 0.
//press_count - число событий нажатия в очереди: только нажатия несут смысл,
//отпускания остаются стоять в очереди до следующего нажатия - по head != tail
//"тишину" не определить
#define WM_KBD_SH_MAGIC      0x4B424420u   //'KBD ' - магия заголовка
#define WM_KBD_SH_VA_BASE    0x4BE00000u   //Страница между окном LFB WM
                                            //(0x4B000000, максимум 0x4B800000),
                                            //страницей мыши (0x4BF00000)
                                            //и окном GUI-слотов (0x4C000000)

//Заголовок зеркала очереди клавиатуры WM (ядро пишет, WM читает)
typedef struct
{
    uint32_t magic;                        //WM_KBD_SH_MAGIC
    uint32_t generation;                   //растет при каждом изменении очереди
    uint32_t press_count;                  //событий нажатия (type = 1) в очереди
    uint32_t head, tail;                   //зеркало индексов кольца (TTY_KBD_BUF_SIZE)
} wm_kbd_shdr_t;



typedef struct
{
    //out:
    uint32_t sh_va;                        //база страницы (0 = нет, фолбэк на SYS_KBD_HIT)
} wm_kbd_map_arg_t;

//=== Разделяемая сводка GUI-слотов ===
//Структурный снимок множества GUI-слотов в одной странице:
//открыт/закрыт, геометрия, владелец, режим канваса.
//Ядро - единственный писатель (обновляет при каждом изменении слота: открытие, закрытие, ресайз),
//WM читает напрямую (WM_STATE_SH_VA_BASE, только чтение) и зовет WIN_SCAN
//только при смене версии.
//Контент слотов здесь не живет:
//У shared-слотов он в заголовке канваса (WM читает его сам), у legacy-слотов - только
//через WIN_SCAN/WIN_GET

//Заголовок снимка множества слотов (ядро пишет, WM читает).
//Индекс массива i = слот win_id = i + 1
typedef struct
{
    uint32_t magic;                        //WM_STATE_SH_MAGIC
    uint32_t generation;                   //растет при любом изменении снимка
    uint32_t state[WM_GUI_MAX];            //1 = слот открыт
    uint32_t shared[WM_GUI_MAX];           //1 = разделяемый канвас (контент в заголовке слота)
    uint32_t w[WM_GUI_MAX];
    uint32_t h[WM_GUI_MAX];
    uint32_t cpp[WM_GUI_MAX];
    uint32_t owner_pid[WM_GUI_MAX];
    uint32_t owner_tty[WM_GUI_MAX];
} wm_state_shdr_t;


typedef struct
{
    //out:
    uint32_t sh_va;                        //база страницы (0 = нет, фолбэк на WIN_SCAN)
} wm_state_map_arg_t;

#endif
