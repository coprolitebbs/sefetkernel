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

#include "../../include/ustd.h"
#include "../../include/umemory.h"
#include "../../include/uimage.h"
#include "../../../include-kernel/lib.h"
#include "../../include/uconfig.h"
#include "../../include/fileattrs.h"
#include "../../include/syscall.h"
#include "../../../include-kernel/locale_types.h"
#include "include/sekhmet.h"

#define MAX_CMD_LEN 256
#define MAX_ARGS 16
#define HELP_BUF_SIZE 254
#define MAX_ENV_PATHS 8
#define MAX_PATH_LEN  64

locale_keymap_t g_keymap;
static int g_keymap_locale_idx = -1;

char* appname_default = "Сехмет";


img_loading_struct_t loading_struct;



#define HISTORY_MAX 16
char cmd_history[HISTORY_MAX][MAX_CMD_LEN];
int history_count = 0;
int history_write_idx = 0;
int history_browse_idx = -1;

char startup_paths[MAX_ENV_PATHS][MAX_PATH_LEN];
int startup_paths_count = 0;
char greeting[128], greeting2[150], appname[32], prompt_format[128], help_path[128], help_notfound[64];
char f_execute_mess[64], wallp_load[32], f_cd_mess[64], exit_mess[64], awake_mess[20], awake_failed_mess[64];
//Имя текущего пользователя терминала.
//Заполняется командой chuser
//(начальный вход делает login — shell имени не знает, поэтому до chuser
//$user в промпте рендерится как пусто).
char cur_user[32] = "";

uint32_t cursor_char = '_';

//Редактор строки ввода
//
//Строка рисуется ядром посимвольно через STDOUT, а позиционирование курсора —
//абсолютными ANSI-координатами CUP (\x1B[<row>;<col>H) от якоря — ячейки экрана,
//где начинается промпт.
//Перерисовка происходит только по изменению и точечно:
//   — допечатывается хвост от позиции курсора;
//   — стирается лишний хвост прежней отрисовки;
//   — курсор возвращается на свое место.
//Мигающий курсор рисует ядро (kconsole_update_cursor),
// Сехмет после каждого изменения сообщает ему позицию и смещение курсора через u_tty_line_edit()
static uint32_t line_cols = 80;   //ширина консоли в ячейках
static int      line_anchor_col = 0; //позиция - колонка начала строки (промпта)
static int      line_anchor_row = 0; //позиция - экранная строка начала строки
static int      line_last_end_off = 0; //длина прошлой отрисовки от якоря (ячейки)
static int      line_prompt_v = 0;  //видимая длина промпта текущей строки

//Экранная позиция ячейки для смещения от якоря (с учетом переноса)
static void line_cell_pos(int off, int *row, int *col)
{
    int cols = (int)line_cols;
    if (cols <= 0)
    {
        cols = 80;
    }
    int total = line_anchor_col + off;
    *row = line_anchor_row + total / cols;
    *col = total % cols;
}

//Дописывает в буфер число в десятичной записи, возвращает новый индекс
static int line_emit_uint(char *out, int n, uint32_t v)
{
    char tmp[6];
    int t = 0;
    if (v == 0)
    {
        out[n++] = '0';
        return n;
    }
    while (v > 0 && t < (int)sizeof(tmp))
    {
        tmp[t++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (t > 0)
    {
        out[n++] = tmp[--t];
    }
    return n;
}

//Дописывает CUP-последовательность \x1B[<row+1>;<col+1>H, возвращает новый индекс
static int line_emit_cup(char *out, int n, int row, int col)
{
    out[n++] = '\x1B';
    out[n++] = '[';
    n = line_emit_uint(out, n, (uint32_t)(row + 1));
    out[n++] = ';';
    n = line_emit_uint(out, n, (uint32_t)(col + 1));
    out[n++] = 'H';
    return n;
}

//Сообщает ядру, где стоит курсор строки (для мигания), и запоминает длину отрисовки
static void line_sync_cursor(int cur_off, int end_off)
{
    u_tty_line_edit(1,
                    (uint32_t)line_anchor_col | ((uint32_t)line_anchor_row << 16),
                    (uint32_t)cur_off);
    line_last_end_off = end_off;
}

//Видимая длина строки в ячейках (реализация ниже по файлу)
static int get_visible_length(const char *str, int bytes_limit);

//Показать курсор на новом месте без перерисовки текста (стрелки, HOME/END):
//один CUP + сообщение ядру, ни одна ячейка текста не перерисовывается
static void line_move_cursor(const char *buffer, int curr_idx)
{
    char out[24];
    int row, col;
    int off = line_prompt_v + get_visible_length(buffer, curr_idx);
    line_cell_pos(off, &row, &col);
    int n = line_emit_cup(out, 0, row, col);
    u_write(STDOUT, out, n);
    u_tty_line_edit(1,
                    (uint32_t)line_anchor_col | ((uint32_t)line_anchor_row << 16),
                    (uint32_t)off);
}

//Определяет, съехал ли экран из-за скролла во время печати, и тянет позицию курсора вверх
//Ожидаемый конец текста — end_row, если реально курсор выше — было прокручивание
static void line_fix_anchor_after_scroll(int end_row, int end_col)
{
    uint32_t qc = 0, qr = 0;
    u_get_console_pos(&qc, &qr);
    int delta = end_row - (int)qr;
    //Колонка должна совпасть, если нет — позицию все равно чинит следующий CUP
    (void)end_col;
    if (delta > 0)
    {
        line_anchor_row -= delta;
        if (line_anchor_row < 0) line_anchor_row = 0;
    }
}

static alias_t g_aliases[MAX_ALIASES];
static int     g_alias_count = 0;

//uint32_t loading_start_pos = 0;
//uint32_t loading_end_pos = 0;
uint32_t loading_pos = 0;
//uint32_t loading_delim = 0;
float loading_delim_f = 0.f;

uint32_t loading_screen_start_pos = 0;
uint32_t loading_screen_end_pos = 0;
uint32_t loading_screen_pos = 0;
uint32_t loading_screen_y = 0;
uint32_t loading_screen_delim = 0;


//Хелперы

//Формирует ключ вида "aliasN_name" / "aliasN_cmd"
static void format_alias_key(char *out, int idx, const char *suffix)
{
    int o = 0;
    const char *p = "alias";
    while (*p) out[o++] = *p++;
    char num[8];
    int n = 0;
    int v = idx;
    if (v == 0) num[n++] = '0';
    while (v > 0)
    {
        num[n++] = '0' + (v % 10);
        v /= 10;
    }
    while (n > 0) out[o++] = num[--n];
    p = suffix;
    while (*p) out[o++] = *p++;
    out[o] = '\0';
}

//Загружает алиасы из секции {aliases} уже открытого конфига
static void load_aliases(cfg_file_t *cfg)
{
    g_alias_count = 0;
    for (int i = 1; i <= MAX_ALIASES; i++)
    {
        char name_key[32], cmd_key[32];
        format_alias_key(name_key, i, "_name");
        format_alias_key(cmd_key,  i, "_cmd");

        char a_name[ALIAS_NAME_LEN];
        char a_cmd [ALIAS_CMD_LEN];
        a_name[0] = '\0';
        a_cmd[0] = '\0';

        if (!cfg_read_string(cfg, "aliases", name_key, NULL, a_name, sizeof(a_name))) break;
        if (!cfg_read_string(cfg, "aliases", cmd_key,  NULL, a_cmd,  sizeof(a_cmd)))  break;
        if (a_name[0] == '\0') break;

        strncpy(g_aliases[g_alias_count].name, a_name, ALIAS_NAME_LEN - 1);
        g_aliases[g_alias_count].name[ALIAS_NAME_LEN - 1] = '\0';
        strncpy(g_aliases[g_alias_count].cmd,  a_cmd,  ALIAS_CMD_LEN  - 1);
        g_aliases[g_alias_count].cmd [ALIAS_CMD_LEN  - 1] = '\0';
        g_alias_count++;
    }
}

//Однократное раскрытие первого слова, если это алиас
static void expand_aliases(char *cmdline, int max_len)
{
    if (g_alias_count == 0) return;

    int i = 0;
    while (cmdline[i] && cmdline[i] != ' ' && cmdline[i] != '\t') i++;
    int name_len = i;
    if (name_len == 0 || name_len >= ALIAS_NAME_LEN) return;

    char name[ALIAS_NAME_LEN];
    int j = 0;
    for (j = 0; j < name_len; j++) name[j] = cmdline[j];
    name[j] = '\0';

    for (int k = 0; k < g_alias_count; k++)
    {
        if (strcmp(g_aliases[k].name, name) != 0) continue;

        int cmd_len  = strlen(g_aliases[k].cmd);
        int rest_len = strlen(cmdline + name_len); //обычно начинается с пробела
        if (cmd_len + rest_len >= max_len) return; //не влезает — не трогаем

        char tmp[MAX_CMD_LEN];
        int o = 0;
        for (int m = 0; m < cmd_len; m++) tmp[o++] = g_aliases[k].cmd[m];
        for (int m = 0; m <= rest_len; m++) tmp[o++] = cmdline[name_len + m];
        for (int m = 0; m < o; m++) cmdline[m] = tmp[m];
        return; //однократное раскрытие, как в bash по умолчанию
    }
}

//Обёртка, потому что SYS_WRITE режет на 4096
static int write_all(int fd, const char *buf, uint32_t len)
{
    uint32_t written = 0;
    while (written < len)
    {
        uint32_t chunk = len - written;
        if (chunk > 4096) chunk = 4096;
        int r = u_write(fd, buf + written, chunk);
        if (r <= 0) return -1;
        written += (uint32_t)r;
    }
    return 0;
}

//Переписывает секцию {aliases} в конфиге, не трогая остальное
static int save_aliases_to_config(void)
{
    const char *path = "/config/sekhmet/config.cfg";

    int fd = open(path, FS_OPEN_READ);
    if (fd < 0) return -1;

    u_stat_t st;
    if (stat(path, &st) < 0 || st.size == 0 || st.size > 65536)
    {
        close(fd);
        return -1;
    }

    char *buf = (char*)malloc(st.size + 1);
    if (!buf)
    {
        close(fd);
        return -1;
    }

    uint32_t total = 0;
    while (total < st.size)
    {
        uint32_t c = st.size - total;
        if (c > 4096) c = 4096;
        int r = u_read(fd, buf + total, c);
        if (r <= 0) break;
        total += (uint32_t)r;
    }
    close(fd);
    if (total < st.size)
    {
        free(buf);
        return -1;
    }
    buf[total] = '\0';

    //Ищем границы секции {aliases}
    int aliases_start = -1;
    int aliases_end   = -1;
    uint32_t line_start = 0;
    int in_aliases = 0;
    while (line_start <= total)
    {
        uint32_t line_end = line_start;
        while (line_end < total && buf[line_end] != '\n') line_end++;
        uint32_t ts = line_start, te = line_end;
        while (ts < te && (buf[ts] == ' ' || buf[ts] == '\t' || buf[ts] == '\r')) ts++;
        while (te > ts && (buf[te-1] == ' ' || buf[te-1] == '\t' || buf[te-1] == '\r')) te--;

        if (te - ts >= 2 && buf[ts] == '{' && buf[te-1] == '}')
        {
            if (te - ts == 9 && strncmp(buf + ts, "{aliases}", 9) == 0)
            {
                aliases_start = (int)line_start;
                in_aliases = 1;
            }
            else if (in_aliases)
            {
                aliases_end = (int)line_start;
                in_aliases = 0;
                break;
            }
        }
        if (line_end >= total) break;
        line_start = line_end + 1;
    }
    if (aliases_start >= 0 && aliases_end < 0) aliases_end = (int)total;

    //Перезапись файла
    fd = open(path, FS_OPEN_WRITE | FS_OPEN_CREATE | FS_OPEN_TRUNCATE);
    if (fd < 0)
    {
        free(buf);
        return -1;
    }

    int ret = 0;

    //Префикс — всё до {aliases}; если {aliases} не было — весь файл
    uint32_t prefix_end = (aliases_start >= 0) ? (uint32_t)aliases_start : total;
    if (prefix_end > 0 && ret == 0)
    {
        if (write_all(fd, buf, prefix_end) < 0) ret = -1;
        //Чтобы новый заголовок не приклеился к последней строке файла
        if (ret == 0 && buf[prefix_end - 1] != '\n')
        {
            if (write_all(fd, "\n", 1) < 0) ret = -1;
        }
    }

    if (ret == 0)
    {
        const char *hdr = "{aliases}\n";
        if (write_all(fd, hdr, (uint32_t)strlen(hdr)) < 0) ret = -1;
    }
    for (int i = 0; i < g_alias_count && ret == 0; i++)
    {
        char line[256];
        int n = 0;
        const char *p = "alias";
        while (*p) line[n++] = *p++;
        char num[8];
        int nn = 0;
        int v = i + 1;
        if (v == 0) num[nn++] = '0';
        while (v > 0)
        {
            num[nn++] = '0' + (v % 10);
            v /= 10;
        }
        while (nn > 0) line[n++] = num[--nn];
        p = "_name=";
        while (*p) line[n++] = *p++;
        for (int j = 0; g_aliases[i].name[j] && n < 250; j++) line[n++] = g_aliases[i].name[j];
        line[n++] = '\n';
        if (write_all(fd, line, n) < 0)
        {
            ret = -1;
            break;
        }

        n = 0;
        p = "alias";
        while (*p) line[n++] = *p++;
        nn = 0;
        v = i + 1;
        if (v == 0) num[nn++] = '0';
        while (v > 0)
        {
            num[nn++] = '0' + (v % 10);
            v /= 10;
        }
        while (nn > 0) line[n++] = num[--nn];
        p = "_cmd=";
        while (*p) line[n++] = *p++;
        for (int j = 0; g_aliases[i].cmd[j] && n < 250; j++) line[n++] = g_aliases[i].cmd[j];
        line[n++] = '\n';
        if (write_all(fd, line, n) < 0)
        {
            ret = -1;
            break;
        }
    }

    if (ret == 0 && aliases_end >= 0 && (uint32_t)aliases_end < total)
    {
        if (write_all(fd, buf + aliases_end, total - (uint32_t)aliases_end) < 0) ret = -1;
    }

    close(fd);
    free(buf);
    return ret;
}

//Встроенная команда alias
static int cmd_alias(int argc, char *args[])
{
    if (argc == 1)
    {
        for (int i = 0; i < g_alias_count; i++)
        {
            printf("%s=%s\n", g_aliases[i].name, g_aliases[i].cmd);
        }
        return 0;
    }

    if (strcmp(args[1], "-delete") == 0)
    {
        if (argc < 3)
        {
            printf("Использование: alias -delete <name>\n");
            return -1;
        }
        int found = -1;
        for (int i = 0; i < g_alias_count; i++)
        {
            if (strcmp(g_aliases[i].name, args[2]) == 0)
            {
                found = i;
                break;
            }
        }
        if (found < 0)
        {
            printf("alias: %s: не найдена\n", args[2]);
            return -1;
        }
        for (int i = found; i < g_alias_count - 1; i++) g_aliases[i] = g_aliases[i + 1];
        g_alias_count--;
        if (save_aliases_to_config() < 0)
        {
            printf("alias: Ошибка записи конфига\n");
            return -1;
        }
        return 0;
    }

    if (argc < 3)
    {
        printf("Использование: alias <name> <command> [args...]\n");
        return -1;
    }

    //Собираем команду из args[2..] обратно в строку
    char cmd_buf[ALIAS_CMD_LEN];
    int o = 0;
    for (int i = 2; i < argc; i++)
    {
        if (i > 2 && o < ALIAS_CMD_LEN - 1) cmd_buf[o++] = ' ';
        for (int j = 0; args[i][j] && o < ALIAS_CMD_LEN - 1; j++)
            cmd_buf[o++] = args[i][j];
    }
    cmd_buf[o] = '\0';
    if (o == 0)
    {
        printf("alias: Пустая команда\n");
        return -1;
    }

    int name_len = strlen(args[1]);
    if (name_len == 0 || name_len >= ALIAS_NAME_LEN)
    {
        printf("alias: Имя слишком длинное (макс %d)\n", ALIAS_NAME_LEN - 1);
        return -1;
    }

    int found = -1;
    for (int i = 0; i < g_alias_count; i++)
    {
        if (strcmp(g_aliases[i].name, args[1]) == 0)
        {
            found = i;
            break;
        }
    }
    if (found < 0)
    {
        if (g_alias_count >= MAX_ALIASES)
        {
            printf("alias: Слишком много алиасов (макс %d)\n", MAX_ALIASES);
            return -1;
        }
        found = g_alias_count++;
    }

    strncpy(g_aliases[found].name, args[1], ALIAS_NAME_LEN - 1);
    g_aliases[found].name[ALIAS_NAME_LEN - 1] = '\0';
    strncpy(g_aliases[found].cmd,  cmd_buf, ALIAS_CMD_LEN  - 1);
    g_aliases[found].cmd [ALIAS_CMD_LEN  - 1] = '\0';

    if (save_aliases_to_config() < 0)
    {
        printf("alias: Ошибка записи конфига\n");
        return -1;
    }
    return 0;
}




static void ensure_keymap(void)
{
    int idx = u_locale_get();
    if (idx < 0) idx = 0;
    if (idx == g_keymap_locale_idx) return;
    if (u_locale_get_keymap(&g_keymap) == 0)
    {
        g_keymap_locale_idx = idx;
    }
}

//UTF-8 encoder: code point -> 1..4 байта
static int utf8_encode(uint32_t cp, uint8_t *out)
{
    if (cp == 0) return 0;
    if (cp < 0x80)
    {
        out[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800)
    {
        out[0] = 0xC0 | (cp >> 6);
        out[1] = 0x80 | (cp & 0x3F);
        return 2;
    }
    if (cp < 0x10000)
    {
        out[0] = 0xE0 | (cp >> 12);
        out[1] = 0x80 | ((cp >> 6) & 0x3F);
        out[2] = 0x80 | (cp & 0x3F);
        return 3;
    }
    out[0] = 0xF0 | (cp >> 18);
    out[1] = 0x80 | ((cp >> 12) & 0x3F);
    out[2] = 0x80 | ((cp >> 6)  & 0x3F);
    out[3] = 0x80 | (cp & 0x3F);
    return 4;
}


void trim_newline(char *str)
{
    int i = 0;
    while (str[i] != '\0')
    {
        if (str[i] == '\n' || str[i] == '\r')
        {
            str[i] = '\0';
            break;
        }
        i++;
    }
}


static void build_prompt(char *out, int max_len, const char *cwd)
{
    if (max_len <= 0) return;
    int oi = 0;
    const char *p = prompt_format;
    while (*p && oi < max_len - 1)
    {
        if (p[0] == '$' && strncmp(p, "$appname", 8) == 0)
        {
            for (int i = 0; appname[i] && oi < max_len - 1; i++)
                out[oi++] = appname[i];
            p += 8;
        }
        else if (p[0] == '$' && strncmp(p, "$cwd", 4) == 0)
        {
            if (cwd)
            {
                for (int i = 0; cwd[i] && oi < max_len - 1; i++)
                    out[oi++] = cwd[i];
            }
            p += 4;
        }
        else if (p[0] == '$' && strncmp(p, "$user", 5) == 0)
        {
            for (int i = 0; cur_user[i] && oi < max_len - 1; i++)
                out[oi++] = cur_user[i];
            p += 5;
        }
        else
        {
            out[oi++] = *p++;
        }
    }
    out[oi] = '\0';
}


int parse_command(char *cmdline, char *args[])
{
    int argc = 0, i = 0, arg_start = -1;
    while (cmdline[i] != '\0')
    {
        if (cmdline[i] == ' ' || cmdline[i] == '\t')
        {
            if (arg_start != -1)
            {
                cmdline[i] = '\0';
                args[argc++] = &cmdline[arg_start];
                arg_start = -1;
            }
        }
        else
        {
            if (arg_start == -1) arg_start = i;
        }
        if (argc >= (MAX_ARGS - 1)) break;
        i++;
    }
    if (arg_start != -1 && argc < (MAX_ARGS - 1)) args[argc++] = &cmdline[arg_start];
    args[argc] = NULL;
    return argc;
}

void autocomplete_file(char *buffer, int *pos, int *curr_idx)
{
    char cwd[256];
    getcwd(cwd, 255);
    int fd = open(cwd, FS_OPEN_READ);
    if (fd < 0) return;

    char prefix[64];
    int start = *curr_idx;
    while (start > 0 && buffer[start - 1] != ' ') start--;
    int len = *curr_idx - start;
    for (int i = 0; i < len; i++) prefix[i] = buffer[start + i];
    prefix[len] = '\0';
    u_dirent_t entry;
    while (u_readdir(fd, &entry) == FS_OK)
    {
        if (strncmp(entry.name, prefix, len) == 0 && strlen(entry.name) > len)
        {
            const char *match = &entry.name[len];
            int match_len = strlen(match);
            if (*pos + match_len >= MAX_CMD_LEN - 2) break;
            if (*curr_idx < *pos)
            {
                for (int i = *pos - 1; i >= *curr_idx; i--)
                {
                    buffer[i + match_len] = buffer[i];
                }
            }
            for (int i = 0; i < match_len; i++)
            {
                buffer[*curr_idx + i] = match[i];
            }
            *pos += match_len;
            *curr_idx += match_len;
            buffer[*pos] = '\0';
            break;
        }
    }
    close(fd);
}


//Видимая длина строки в ячейках, читает кодпойнты UTF-8, пропуская ESC-последовательности (чтобы цветной промпт не ломал расчет)
static int get_visible_length(const char *str, int bytes_limit)
{
    int visible = 0;
    bool in_ansi = false;
    for (int i = 0; i < bytes_limit && str[i] != '\0'; i++)
    {
        unsigned char c = (unsigned char)str[i];
        if (in_ansi)
        {
            //ESC CSI завершается буквой
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) in_ansi = false;
            continue;
        }
        if (c == 0x1B)
        {
            in_ansi = true;
            continue;
        }
        if ((c & 0xC0) != 0x80)
        {
            visible++;
        }
    }
    return visible;
}


static bool is_valid_executable(const char *path)
{
    int fd = open(path, FS_OPEN_READ);
    if (fd < 0) return false;

    uint8_t magic[4] = {0, 0, 0, 0};
    int n = u_read(fd, magic, 4);
    close(fd);

    if (n < 4) return false;

    //ELF
    if (magic[0] == 0x7F && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F')
        return true;


    //Для .bin — добавить его сигнатуру сюда,
    //например: if (magic[0] == 'B' && magic[1] == 'I' && magic[2] == 'N') return true;
    //Пока не надо

    return false;
}

// Перерисовка строки ввода
//
// with_prompt = true  — полная отрисовка от якоря (промпт + весь текст):
//      первый вывод, история, автодополнение, Enter
// with_prompt = false — точечная правка: допечатать хвост от edit_from —
//   индекса байта, с которого началась правка
//В обоих случаях лишний хвост прошлой отрисовки стирается, курсор возвращается точно на свою
//ячейку, ядру сообщается позиция мигающего курсора
static void redraw_line_with_cursor(const char *buffer, int pos, int curr_idx, int edit_from, bool with_prompt)
{
    static char out[1280];
    int n = 0;

    char prompt_buf[192];
    int prompt_v = 0;
    if (with_prompt)
    {
        char cwd_buf[256];
        getcwd(cwd_buf, 255);
        build_prompt(prompt_buf, sizeof(prompt_buf), cwd_buf);
        prompt_v = get_visible_length(prompt_buf, (int)strlen(prompt_buf));
        line_prompt_v = prompt_v;
    }
    else
    {
        prompt_v = line_prompt_v;
    }

    int cur_off = prompt_v + get_visible_length(buffer, curr_idx);
    int end_off = prompt_v + get_visible_length(buffer, pos);

    int cur_row, cur_col, end_row, end_col;
    line_cell_pos(cur_off, &cur_row, &cur_col);
    line_cell_pos(end_off, &end_row, &end_col);

    //1) Печать. Полная отрисовка всегда идет от позиции курсора (промпт + весь текст)
    if (with_prompt)
    {
        n = line_emit_cup(out, 0, line_anchor_row, line_anchor_col);
        for (const char *p = prompt_buf; *p && n < (int)sizeof(out) - 32; p++) out[n++] = *p;
        for (int i = 0; i < pos && n < (int)sizeof(out) - 32; i++) out[n++] = buffer[i];
    }
    else
    {
        if (edit_from < 0 || edit_from > pos) edit_from = curr_idx;
        int from_off = prompt_v + get_visible_length(buffer, edit_from);
        int from_row, from_col;
        line_cell_pos(from_off, &from_row, &from_col);
        n = line_emit_cup(out, 0, from_row, from_col);
        for (int i = edit_from; i < pos && n < (int)sizeof(out) - 32; i++) out[n++] = buffer[i];
    }
    u_write(STDOUT, out, n);

    //2) Если при печати экран прокрутился (текст уперся в низ экрана) —
    //позиция курсорауезжает вверх, пересчитываем позиции по скорректированному якорю
    line_fix_anchor_after_scroll(end_row, end_col);
    line_cell_pos(cur_off, &cur_row, &cur_col);
    line_cell_pos(end_off, &end_row, &end_col);

    //3) Стираем только то, что осталось после нового конца текста
    n = 0;
    if (end_off < line_last_end_off)
    {
        n = line_emit_cup(out, 0, end_row, end_col);
        out[n++] = '\x1B';
        out[n++] = '[';
        out[n++] = 'K';
        int old_row, old_col;
        line_cell_pos(line_last_end_off, &old_row, &old_col);
        for (int r = end_row + 1; r <= old_row; r++)
        {
            n = line_emit_cup(out, n, r, 0);
            out[n++] = '\x1B';
            out[n++] = '[';
            out[n++] = 'K';
        }
    }

    //4) Курсор — точно на свою ячейку
    n = line_emit_cup(out, n, cur_row, cur_col);
    if (n > 0) u_write(STDOUT, out, n);

    //5) Ядро знает, где мигать курсором
    line_sync_cursor(cur_off, end_off);
}



void sekhmet_read_line(char *buffer, int max_len)
{
    int pos = 0;
    int curr_idx = 0;
    bool shift_active = false;
    bool extended_prefix = false;
    buffer[0] = '\0';

    ensure_keymap();

    //Геометрия консоли и позиция
    uint32_t gc = 0, gr = 0, gw = 0, gh = 0;
    u_get_console_geometry(&gc, &gr, &gw, &gh);
    if (gc > 0) line_cols = gc;

    uint32_t qc = 0, qr = 0;
    u_get_console_pos(&qc, &qr);
    //Ядро переносит строку лениво:
    //После печати последней колонки курсор стоит за строкой (col == line_cols), а не на новой строке. Нормализуем якорь:
    //промпт обязан печататься с начала свежей строки
    if (line_cols > 0 && qc >= line_cols)
    {
        qc = 0;
        qr++;
    }
    line_anchor_col = (int)qc;
    line_anchor_row = (int)qr;
    line_prompt_v = 0;
    line_last_end_off = 0;

    //Глиф курсора из config.cfg - мигает им ядро
    u_tty_line_edit(2, cursor_char, 0);

    redraw_line_with_cursor(buffer, pos, curr_idx, 0, true);

    while (1)
    {
        if (!u_kbhit())
        {
            //Ждем клавиши.
            //Никаких перерисовок по таймеру — мигание курсора делает ядро, строка не трогается
            yield();
            continue;
        }
        ensure_keymap();

        uint32_t ev = u_read_scancode();
        if (ev == 0)
        {
            yield();
            continue;
        }

        uint8_t scancode = ev & 0xFF;
        uint8_t type = (ev >> 8) & 0xFF;

        if (scancode == 0x2A || scancode == 0x36)
        {
            if (type == 1) shift_active = true;
            if (type == 0) shift_active = false;
            continue;
        }
        /*
        if (scancode == 0x38){
            if (type == 1) kbd_lang_ru = !kbd_lang_ru;
            continue;
        }*/
        if (scancode == 0xE0)
        {
            if (type == 1) extended_prefix = true;
            continue;
        }
        if (type == 0)
        {
            extended_prefix = false;
            continue;
        }
        if (extended_prefix)
        {
            extended_prefix = false;

            if (scancode == 0x4B)
            {
                if (curr_idx > 0)
                {
                    curr_idx--;
                    if (curr_idx > 0 && (buffer[curr_idx] & 0xC0) == 0x80)
                    {
                        curr_idx--;
                    }
                    //Текст не менялся — только переставляем курсор
                    line_move_cursor(buffer, curr_idx);
                }
                continue;
            }
            if (scancode == 0x4D)
            {
                if (curr_idx < pos)
                {
                    curr_idx++;
                    if (curr_idx < pos && (buffer[curr_idx] & 0xC0) == 0x80)
                    {
                        curr_idx++;
                    }
                    line_move_cursor(buffer, curr_idx);
                }
                continue;
            }
            if (scancode == 0x48)
            {
                if (history_count > 0)
                {
                    if (history_browse_idx == -1)
                    {
                        history_browse_idx = (history_write_idx - 1 + HISTORY_MAX) % HISTORY_MAX;
                    }
                    else
                    {
                        int oldest = (history_write_idx - history_count + HISTORY_MAX) % HISTORY_MAX;
                        if (history_browse_idx != oldest)
                        {
                            history_browse_idx = (history_browse_idx - 1 + HISTORY_MAX) % HISTORY_MAX;
                        }
                    }
                    strcpy(buffer, cmd_history[history_browse_idx]);
                    pos = strlen(buffer);
                    curr_idx = pos;
                    redraw_line_with_cursor(buffer, pos, curr_idx, 0, true);
                }
                continue;
            }
            if (scancode == 0x50)
            {
                if (history_browse_idx != -1)
                {
                    int fresh_idx = (history_write_idx - 1 + HISTORY_MAX) % HISTORY_MAX;
                    if (history_browse_idx == fresh_idx)
                    {
                        history_browse_idx = -1;
                        buffer[0] = '\0';
                        pos = 0;
                        curr_idx = 0;
                    }
                    else
                    {
                        history_browse_idx = (history_browse_idx + 1) % HISTORY_MAX;
                        strcpy(buffer, cmd_history[history_browse_idx]);
                        pos = strlen(buffer);
                        curr_idx = pos;
                    }
                    redraw_line_with_cursor(buffer, pos, curr_idx, 0, true);
                }
                continue;
            }
            if (scancode == 0x47)
            {
                curr_idx = 0;
                line_move_cursor(buffer, curr_idx);
                continue;
            }
            if (scancode == 0x4F)
            {
                curr_idx = pos;
                line_move_cursor(buffer, curr_idx);
                continue;
            }
            if (scancode == 0x53)
            {
                if (curr_idx < pos)
                {
                    int del_bytes = 1;
                    if (curr_idx < pos - 1 && (uint8_t)buffer[curr_idx] >= 0xD0 && (uint8_t)buffer[curr_idx] <= 0xD1)
                    {
                        del_bytes = 2;
                    }
                    for (int i = curr_idx + del_bytes; i <= pos; i++)
                    {
                        buffer[i - del_bytes] = buffer[i];
                    }
                    pos -= del_bytes;
                    buffer[pos] = '\0';
                    //DEL: хвост съезжает влево от курсора — печать от новой curr_idx
                    redraw_line_with_cursor(buffer, pos, curr_idx, curr_idx, false);
                }
                continue;
            }
            continue;
        }
        if (scancode == 0x1C)
        {
            buffer[pos] = '\0';
            curr_idx = pos;

            //Финальное эхо:
            //Полная отрисовка строки от якоря — гарантирует целостный текст команды
            //независимо от того, как его правили
            redraw_line_with_cursor(buffer, pos, curr_idx, 0, true);

            //Перевод строки под конец текста. Если текст кончился ровно на границе экранной строки,
            // консоль уже перенесла курсор на свежую строку — лишний перевод не нужен.
            //Смещение считается от позиции курсора (он может быть не в нулевой колонке — см. line_cell_pos)
            int end_off_total = line_prompt_v + get_visible_length(buffer, pos);
            if (!(end_off_total > 0 && line_cols > 0 &&
                    ((line_anchor_col + end_off_total) % (int)line_cols) == 0))
            {
                char nl = '\n';
                u_write(STDOUT, &nl, 1);
            }

            //Строка завершена: Прячем мигающий курсор ядра на время вывода
            u_tty_line_edit(0, 0, 0);
            line_last_end_off = 0;

            if (pos > 0)
            {
                strncpy(cmd_history[history_write_idx], buffer, MAX_CMD_LEN - 1);
                history_write_idx = (history_write_idx + 1) % HISTORY_MAX;
                if (history_count < HISTORY_MAX) history_count++;
            }
            history_browse_idx = -1;

            return;
        }
        if (scancode == 0x0E)
        {
            if (curr_idx > 0)
            {
                int del_bytes = 1;
                if (curr_idx > 1 && (buffer[curr_idx - 1] & 0xC0) == 0x80)
                {
                    del_bytes = 2;
                }
                for (int i = curr_idx; i <= pos; i++)
                {
                    buffer[i - del_bytes] = buffer[i];
                }
                pos -= del_bytes;
                curr_idx -= del_bytes;
                buffer[pos] = '\0';
                //Backspace: Хвост съезжает влево от курсора — печать от новой curr_idx
                redraw_line_with_cursor(buffer, pos, curr_idx, curr_idx, false);
            }
            continue;
        }
        if (scancode == 0x0F)
        {
            int edit_from = curr_idx; //Начало правки до вставки автодополнения
            autocomplete_file(buffer, &pos, &curr_idx);
            redraw_line_with_cursor(buffer, pos, curr_idx, edit_from, false);
            continue;
        }
        if (scancode < 128)
        {
            uint32_t cp = shift_active ? g_keymap.shift[scancode] : g_keymap.normal[scancode];
            if (cp != 0)
            {
                uint8_t utf8[4];
                int step = utf8_encode(cp, utf8);
                if (step > 0 && pos + step < max_len - 2)
                {
                    if (curr_idx < pos)
                    {
                        for (int i = pos; i >= curr_idx; i--)
                            buffer[i + step] = buffer[i];
                    }
                    for (int i = 0; i < step; i++)
                        buffer[curr_idx + i] = utf8[i];
                    int edit_from = curr_idx; //Начало правки, здесь теперь новый символ
                    curr_idx += step;
                    pos      += step;
                    buffer[pos] = '\0';
                    redraw_line_with_cursor(buffer, pos, curr_idx, edit_from, false);
                }
            }
        }
    }
}




bool find_executable(const char *cmd_name, char *out_resolved_path, int max_out_len)
{
    char temp_buf[256];
    //Проверяем, не передан ли уже абсолютный/относительный явный путь (содержит '/')
    bool explicit_path = false;
    bool has_dot = false;
    for (int i = 0; cmd_name[i] != '\0'; i++)
    {
        if (cmd_name[i] == '/') explicit_path = true;
        if (cmd_name[i] == '.') has_dot = true;
    }
    if (explicit_path)
    {
        //Если указан явный путь, и в нем уже есть расширение (например, /bin/init.elf)
        strncpy(out_resolved_path, cmd_name, max_out_len - 1);
        out_resolved_path[max_out_len - 1] = '\0';
        if (fileexists(out_resolved_path)) return true;
        //Если расширения нет, пробуем сначала авто-подстановку .elf, затем .bin
        if (!has_dot)
        {
            //Пробуем .elf
            strcpy(temp_buf, cmd_name);
            strcat(temp_buf, ".elf");
            if (fileexists(temp_buf))
            {
                strncpy(out_resolved_path, temp_buf, max_out_len - 1);
                out_resolved_path[max_out_len - 1] = '\0';
                return true;
            }
            //Пробуем .bin
            strcpy(temp_buf, cmd_name);
            strcat(temp_buf, ".bin");
            if (fileexists(temp_buf))
            {
                strncpy(out_resolved_path, temp_buf, max_out_len - 1);
                out_resolved_path[max_out_len - 1] = '\0';
                return true;
            }
        }
        return false;
    }
    //Ищем по массиву путей поиска (startup_paths) из config.cfg
    for (int i = 0; i < startup_paths_count; i++)
    {
        char base_path[128];
        strcpy(base_path, startup_paths[i]);

        int len = strlen(base_path);
        if (len > 0 && base_path[len - 1] != '/')
        {
            strcat(base_path, "/");
        }
        //Если пользователь ввел команду сразу с точкой
        if (has_dot)
        {
            strcpy(temp_buf, base_path);
            strcat(temp_buf, cmd_name);
            if (fileexists(temp_buf))
            {
                strncpy(out_resolved_path, temp_buf, max_out_len - 1);
                out_resolved_path[max_out_len - 1] = '\0';
                return true;
            }
        }
        else
        {
            //Приоритетный поиск: Проверяем наличие .elf версии программы
            strcpy(temp_buf, base_path);
            strcat(temp_buf, cmd_name);
            strcat(temp_buf, ".elf");
            if (fileexists(temp_buf))
            {
                strncpy(out_resolved_path, temp_buf, max_out_len - 1);
                out_resolved_path[max_out_len - 1] = '\0';
                return true;
            }
            //Фолбек-поиск: Проверяем наличие старой .bin версии программы
            strcpy(temp_buf, base_path);
            strcat(temp_buf, cmd_name);
            strcat(temp_buf, ".bin");
            if (fileexists(temp_buf))
            {
                strncpy(out_resolved_path, temp_buf, max_out_len - 1);
                out_resolved_path[max_out_len - 1] = '\0';
                return true;
            }
        }
    }
    //Проверяем локальный путь (текущую рабочую директорию процесса CWD)
    char cwd[256];
    memset(cwd, 0, sizeof(cwd));
    getcwd(cwd, 255);

    int cwd_len = strlen(cwd);
    if (cwd_len > 0 && cwd[cwd_len - 1] != '/')
    {
        strcat(cwd, "/");
    }

    if (has_dot)
    {
        strcpy(temp_buf, cwd);
        strcat(temp_buf, cmd_name);
        if (fileexists(temp_buf))
        {
            strncpy(out_resolved_path, temp_buf, max_out_len - 1);
            out_resolved_path[max_out_len - 1] = '\0';
            return true;
        }
    }
    else
    {
        //Проверяем локальный .elf
        strcpy(temp_buf, cwd);
        strcat(temp_buf, cmd_name);
        strcat(temp_buf, ".elf");
        if (fileexists(temp_buf))
        {
            strncpy(out_resolved_path, temp_buf, max_out_len - 1);
            out_resolved_path[max_out_len - 1] = '\0';
            return true;
        }

        //Проверяем локальный .bin
        strcpy(temp_buf, cwd);
        strcat(temp_buf, cmd_name);
        strcat(temp_buf, ".bin");
        if (fileexists(temp_buf))
        {
            strncpy(out_resolved_path, temp_buf, max_out_len - 1);
            out_resolved_path[max_out_len - 1] = '\0';
            return true;
        }
    }

    return false;
}



void load_config(void)
{
    cfg_file_t *cfg = cfg_open("/config/sekhmet/config.cfg", FS_OPEN_READ, true);
    if (!cfg)
    {
        strcpy(appname, appname_default);
        //strcpy(shell_prompt, appname_default);
        strcpy(prompt_format, "$appname:[$cwd]> ");
        strcpy(help_path, "/config/sekhmet/sekhmet.help");
        printf("%s: %s не найден, используем стандартные параметры.\n",appname,help_path);
        strcpy(startup_paths[0], "/bin");
        startup_paths_count = 1;
        cursor_char = '_'; //Дефолтный фолбек
        g_alias_count = 0;
        return;
    }

    printf("Загрузка конфига, ожидайте...");

    char help_filename[64]= {0};

    cfg_read_string(cfg, "main", "appname", appname_default, appname, 32);
    printf(".");

    //cfg_read_string(cfg, "main", "prompt", "$appname", raw_prompt, 64);printf(".");
    cfg_read_string(cfg, "main", "prompt", "$appname:[$cwd]> ", prompt_format, 128);
    printf(".");
    cfg_read_string(cfg, "main", "greeting", "greeting err", greeting, 128);
    printf(".");
    cfg_read_string(cfg, "main", "greeting2", "greeting err", greeting2, 150);
    printf(".");

    //Парсим и сохраняем кастомный код курсора через встроенную hex-функцию
    cursor_char = cfg_read_hex(cfg, "main", "cursor_code", 0x5F);
    printf("."); //0x5F — это '_'
    cfg_read_string(cfg, "help", "filename", "sekhmet.hlp", help_filename, 64);
    printf(".");
    strcpy(help_path, "/config/sekhmet/");
    strcat(help_path, help_filename);

    cfg_read_string(cfg, "help", "notfound", "File not found", help_notfound, 64);
    printf(".");
    //strrep(shell_prompt, raw_prompt, "$appname", appname, 64);printf(".");
    char raw_paths_buf[256];
    memset(raw_paths_buf, 0, sizeof(raw_paths_buf));
    startup_paths_count = 0;
    cfg_read_string(cfg, "main", "startup_path", "/bin", raw_paths_buf, 256);
    printf(".");

    if (raw_paths_buf[0] != '\0')
    {
        char *token = strtok(raw_paths_buf, ";");
        while (token != NULL && startup_paths_count < MAX_ENV_PATHS)
        {
            strncpy(startup_paths[startup_paths_count], token, MAX_PATH_LEN - 1);
            startup_paths[startup_paths_count][MAX_PATH_LEN - 1] = '\0';
            startup_paths_count++;
            token = strtok(NULL, ";");
        }
    }

    cfg_read_string(cfg, "messages", "f_execute", "Unknown ritual or missing deity", f_execute_mess, 64);
    printf(".");
    cfg_read_string(cfg, "messages", "wallp_load", "Loading wallpaper...", wallp_load, 32);
    printf(".");
    cfg_read_string(cfg, "messages", "f_cd", "cd: no such file or directory", f_cd_mess, 64);
    printf(".");
    cfg_read_string(cfg, "messages", "exit_mess", "shell session dissolved. Looming into darkness", exit_mess, 64);
    printf(".");
    cfg_read_string(cfg, "messages", "awake_mess", "Awakening entity", awake_mess, 20);
    printf(".");
    cfg_read_string(cfg, "messages", "awake_failed", "Ritual failed. Cannot awake entity.", awake_failed_mess, 64);
    printf(".");

    char wp_file[128];
    char wp_flag[32];
    memset(wp_file, 0, 128);
    yield();
    memset(wp_flag, 0, 32);
    cfg_read_string(cfg, "wallpaper", "file", "", wp_file, 128);
    printf(".");
    cfg_read_string(cfg, "wallpaper", "flag", "stretch", wp_flag, 32);
    printf(".");

    //printf("wallpaper file: %s\n",wp_file);

    //Обои - фон основного терминала (tty 0), их ставит только его хозяин:
    //На дискетном образе - этот Сехмет, в ext2-сборке - оконный менеджер.
    //Инстансы Сехмета в окнах (tty_id > 0) свои обои не грузят:
    //Снапшот фона глобальный на всю систему, повторная загрузка из окна затёрла бы обои,
    //поставленные хозяином tty 0
    if (u_getttyid() == 0 && wp_file[0] != '\0' && fileexists(wp_file))
    {
        printf("\n%s %s\n",wallp_load,wp_file);
        uint32_t mode = 0;
        if (strcmp(wp_flag, "tile") == 0) mode = 1;
        else if (strcmp(wp_flag, "stretch") == 0) mode = 2;
        uint32_t scr_pitch = 0, scr_bpp = 0, scr_width = 0, scr_height = 0;

        get_fb_info(&scr_pitch, &scr_bpp, &scr_width, &scr_height);
        if (scr_width == 0 || scr_height == 0 || scr_bpp == 0)
        {
            scr_width = 1024;
            scr_height = 768;
            scr_bpp = 32;
            scr_pitch = 1024 * 4;
        }

        uint8_t *wp_buffer = load_image_to_buffer(wp_file, scr_width, scr_height, scr_bpp, scr_pitch, mode, &loading_struct);
        if (wp_buffer)
        {
            uint32_t wp_size_bytes = scr_height * scr_pitch;
            int res = set_wallpaper(wp_buffer, wp_size_bytes);
            free(wp_buffer);
            if (res == 0) clear_screen();
        }
    }

    load_aliases(cfg);

    cfg_close(cfg);
    printf("\n");
}



//whoami: Показать креды текущего терминала (uid/gid/su).
static void cmd_whoami(void)
{
    printf("uid=%d gid=%d%s\n", u_getuid(), u_getgid(),
           u_getsu() ? " (superuser)" : "");
}

//Строчный ввод для chuser: u_read(0,...) для stdin — getline до '\n'
//(снимаем хвостовой перевод строки, как в login)
static void chuser_read_line(char *buf, int max_len)
{
    int n = u_read(0, buf, max_len - 1);
    if (n < 0) n = 0;
    if (n > max_len - 1) n = max_len - 1;
    buf[n] = '\0';

    int len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
    {
        buf[--len] = '\0';
    }
}

//chuser [имя]: Временная смена пользователя текущего терминала.
//Подпроцесс не спавнится, креды меняются у самого shell —
//все последующие команды наследуют нового пользователя (task_init_creds).
//Аутентификация в ядре (SYS_CHUSER): пароль сверяется с users.cfg в Ring 0.
static void cmd_chuser(int argc, char *args[])
{
    char name[32];
    char pass[48];

    if (argc >= 2 && args[1] && args[1][0])
    {
        int n = 0;
        for (; args[1][n] && n < (int)sizeof(name) - 1; n++) name[n] = args[1][n];
        name[n] = '\0';
    }
    else
    {
        //Cooked-режим: SYS_READ возвращает ASCII-строки, эхо включено
        u_tty_set_flags(0, TTY_KBD_RAW);
        printf("Логин: ");
        chuser_read_line(name, sizeof(name));
    }

    if (name[0] == '\0')
    {
        u_tty_set_flags(TTY_KBD_RAW, TTY_KBD_RAW);
        return;
    }

    //Пароль без эха (TTY_ECHO — флаг текущей задачи, как в login)
    u_tty_set_flags(0, TTY_KBD_RAW);
    u_tty_set_flags(0, TTY_ECHO);
    printf("Пароль: ");
    chuser_read_line(pass, sizeof(pass));
    printf("\n");
    //Возвращаем режимы shell: RAW-сканкоды редактору, эхо — включено
    u_tty_set_flags(TTY_KBD_RAW, TTY_KBD_RAW);
    u_tty_set_flags(TTY_ECHO, TTY_ECHO);

    if (u_chuser(name, pass) != 0)
    {
        printf("chuser: Неверное имя или пароль.\n");
        return;
    }

    //Имя для промпта ($user)
    int n = 0;
    for (; name[n] && n < (int)sizeof(cur_user) - 1; n++) cur_user[n] = name[n];
    cur_user[n] = '\0';

    printf("Теперь вы: %s (uid=%d%s)\n", cur_user, u_getuid(),
           u_getsu() ? ", superuser" : "");
}

//Функция вычитки и печати внешнего текстового файла справки
void show_external_help(void)
{
    int fd = open(help_path, FS_OPEN_READ);
    if (fd < 0)
    {
        printf("%s: %s\n", appname, help_notfound);
        return;
    }
    char buffer[HELP_BUF_SIZE + 2];
    int bytes_read;
    //Поточно вычитываем файл справки чанками по 254 байта
    while (1)
    {
        memset(buffer, 0, HELP_BUF_SIZE + 2);
        bytes_read = u_read(fd, buffer, HELP_BUF_SIZE);
        if (bytes_read <= 0)
        {
            break;
        }
        buffer[bytes_read] = '\0';
        printf("%s", buffer);//Выводим текст в TTY поток консоли Сехмет
    }
    close(fd);
    printf("\n");
}




//Фолбэки загрузки изображения
void s_start_loading_phase(uint32_t min_val, uint32_t max_val)
{
    //loading_start_pos = min_val;
    //loading_end_pos = max_val;
    //loading_delim = max_val - min_val;
    if((max_val - min_val) == 0)
    {
        max_val = 1;
        min_val = 0;
    }
    loading_delim_f = 1.f /  (max_val - min_val);
    loading_pos = min_val;

    uint32_t cols,rows,cell_w,cell_h;
    u_get_console_geometry(&cols,&rows,&cell_w,&cell_h);
    printf("\n\n");
    u_get_console_pos(&loading_screen_start_pos,&loading_screen_y);
    //printf("\n");
    loading_screen_start_pos = 1;
    loading_screen_end_pos = cols - 2;
    loading_screen_pos = 1;
    printf("\033[%d;%dH[\033[%d;%dH]",loading_screen_y,loading_screen_start_pos,loading_screen_y,loading_screen_end_pos+1);
    loading_screen_start_pos+=2;
    loading_screen_delim = loading_screen_end_pos - loading_screen_start_pos - 2;
}

void s_loading_page_step(uint32_t current_point)
{
    uint32_t old_lp = loading_pos;
    loading_pos = current_point;

    uint32_t ocpr = (uint32_t)((loading_screen_delim * (loading_delim_f * old_lp))) + loading_screen_start_pos + 1;
    uint32_t cpr = (uint32_t)((loading_screen_delim * (loading_delim_f * current_point))) + loading_screen_start_pos + 1;
    for(uint32_t i = ocpr; i <= cpr; i++)
    {
        //printf("\033[%d;%dH%c",loading_screen_y,i,((i % 2) == 0) ? ((i % 3) == 0) ? 0x05 : 0x04 : 0x20);
        printf("\033[%d;%dH%c",loading_screen_y,i,((i % 2) == 0) ?  0xB0 : 0xB1);
    }
}

void s_stop_loading_phase(void)
{
    printf("\n");
}






int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    char cmd_buf[MAX_CMD_LEN];
    char temp_parse_buf[MAX_CMD_LEN];
    char *args[MAX_ARGS];
    char cwd_buf[256];

    //u_kbd_set_mode(INPUT_MODE_COOKED);
    u_tty_set_flags(TTY_KBD_RAW, TTY_KBD_RAW);

    loading_struct.start_loading_phase = s_start_loading_phase;
    loading_struct.loading_page_step = s_loading_page_step;
    loading_struct.stop_loading_phase = s_stop_loading_phase;

    load_config();
    chdir("/");
    printf("\n%s\n", greeting);
    printf("%s\n\n", greeting2);



    while (1)
    {
        memset(cwd_buf, 0, 256);
        getcwd(cwd_buf, 255);

        //printf("%s :\[%s\]>", shell_prompt, cwd_buf);
        char prompt_buf[192];
        build_prompt(prompt_buf, sizeof(prompt_buf), cwd_buf);
        //printf("%s", prompt_buf);

        sekhmet_read_line(cmd_buf, MAX_CMD_LEN);

        trim_newline(cmd_buf);
        if (cmd_buf[0] == '\0') continue;

        expand_aliases(cmd_buf, MAX_CMD_LEN);
        strcpy(temp_parse_buf, cmd_buf);

        int cmd_argc = parse_command(cmd_buf, args);
        if (cmd_argc == 0) continue;

        int redirect_stdout_fd = -1;
        int redirect_stdin_fd  = -1;
        int saved_stdout       = -1;
        int saved_stdin        = -1;

        //Userspace-парсер знаков перенаправления
        for (int i = 0; i < cmd_argc; i++)
        {
            if (args[i] != NULL && strcmp(args[i], ">") == 0 && i + 1 < cmd_argc)
            {
                char *filename = args[i + 1];
                for (int k = 0; filename[k] != '\0'; k++)
                {
                    if (filename[k] == '\r' || filename[k] == '\n' || filename[k] == ' ')
                    {
                        filename[k] = '\0';
                        break;
                    }
                }
                // 1) Сохраняем настоящий STDOUT в резервный слот (15), не пересекающийся с open()
                saved_stdout = MAX_PROCESS_FDS - 1;
                dup2(STDOUT, saved_stdout);

                // 2) Открываем файл — SYS_OPEN даст ему слот 3
                redirect_stdout_fd = open(filename,
                                          FS_OPEN_CREATE | FS_OPEN_WRITE | FS_OPEN_TRUNCATE);
                if (redirect_stdout_fd >= 0)
                {
                    // 3) Переключаем STDOUT на файл
                    dup2(redirect_stdout_fd, STDOUT);
                    //close() здесь не вызываем — иначе (без refcount) убьём сам файл.
                }
                else
                {
                    //Откат, если файл не открылся
                    dup2(saved_stdout, STDOUT);
                    close(saved_stdout);
                    saved_stdout = -1;
                }

                //Убираем "> filename" из args
                for (int j = i; j < cmd_argc - 2; j++) args[j] = args[j + 2];
                args[cmd_argc - 1] = NULL;
                args[cmd_argc - 2] = NULL;
                cmd_argc -= 2;
                i--;
                break;
            }

        }


        for (int i = 0; i < cmd_argc; i++)
        {
            if (args[i] != NULL)
            {
                int len = strlen(args[i]);
                if (args[i][0] == '"' && args[i][len - 1] == '"')
                {
                    args[i][len - 1] = '\0';
                    args[i] = &args[i][1];
                }
            }
        }

        if (strcmp(args[0], "help") == 0) show_external_help();
        else if (strcmp(args[0], "alias") == 0) cmd_alias(cmd_argc, args);
        else if (strcmp(args[0], "whoami") == 0) cmd_whoami();
        else if (strcmp(args[0], "chuser") == 0) cmd_chuser(cmd_argc, args);
        else if (strcmp(args[0], "clear") == 0) clear_screen();
        else if (strcmp(args[0], "cd") == 0)
        {
            const char *target = "/";
            if (cmd_argc >= 2) target = args[1];
            int res = chdir(target);
            if (res < 0) printf("%s: %s\n", f_cd_mess, target);
        }
        else if (strcmp(args[0], "echo") == 0)
        {
            for (int i = 1; i < cmd_argc; i++)
            {
                if (args[i] != NULL) printf("%s", args[i]);
                if (i < (cmd_argc - 1) && args[i + 1] != NULL) printf(" ");
            }
            printf("\n");
        }
        else if (strcmp(args[0], "exit") == 0)
        {
            printf("%s: %s\n", appname, exit_mess);
            return 0;
        }
        else
        {
            char resolved_path[128];
            memset(resolved_path, 0, sizeof(resolved_path));
            if (find_executable(args[0], resolved_path, 128) /*&& is_valid_executable(resolved_path)*/)
            {
                yield();
                int child_pid = u_spawn(resolved_path, temp_parse_buf);
                //printf("here %d\n",child_pid);
                if (child_pid >= 0) u_wait_deity(child_pid);
                else printf("%s: %s\n", appname, awake_failed_mess);
                //printf("here2 %d\n",child_pid);
            }
            else
            {
                printf("%s: %s: %s\n", appname, f_execute_mess, args[0]);
            }
        }

        if (saved_stdout >= 0)
        {
            dup2(saved_stdout, STDOUT);
            close(saved_stdout);      //освобождаем резервный слот 15
            saved_stdout = -1;
            if (redirect_stdout_fd >= 0)
            {
                close(redirect_stdout_fd);
                redirect_stdout_fd = -1;
            }
        }
        if (saved_stdin >= 0)
        {
            dup2(saved_stdin, STDIN);
            close(saved_stdin);
            saved_stdin = -1;
            if (redirect_stdin_fd >= 0)
            {
                close(redirect_stdin_fd);
                redirect_stdin_fd = -1;
            }
        }
    }
    return 0;
}

