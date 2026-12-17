/*
 * Copyright (C) 2026 SefetOS by Dmitry H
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

//login — вход в систему Sefet OS (Ring 3).
//
//Запускается ядром сразу после загрузки драйверов (boot.cfg: {main}
//login=/bin/login.elf), ДО chorus/sekhmet и автозагрузки:
//Пока на консоли не выполнен вход, kernel_init_thread не стартует userspace.
//
//Схема входа:
//  1. Читает /config/boot/users.cfg ({user:имя}: uid, gid, salt, hash);
//  2. hash = SHA256(salt_hex || пароль), соль лежит в users.cfg открытым текстом;
//  3. При совпадении проверяет /config/boot/groups.cfg: членство в группе
//     superuser даёт флаг su (все проверки прав ядром пропускаются);
//  4. Вызывает SYS_LOGIN — ядро пишет креды в задачу и в сессию терминала.


#include "../../include/ustd.h"
#include "../../include/uconfig.h"
#include "../../include/fileattrs.h"
#include "../../include/syscall.h"   //TTY_ECHO (маскирование пароля)
#include "../../../include-kernel/lib.h"  //strlen и прочие строки lib.c
#include "sha256.h"

#define USERS_CFG_PATH   "/config/boot/users.cfg"
#define GROUPS_CFG_PATH  "/config/boot/groups.cfg"

#define MAX_INPUT        48       //лимит на имя/пароль
#define SALT_HEX_LEN     16       //8 байт соли
#define SUPERUSER_GROUP  "superuser"
#define MAX_ATTEMPTS     3

//--- ввод строки с терминала ---

//Строчный ввод:
//u_read(0, buf, n) для stdin сам является getline —
//он крутит SYS_READ по одному байту до '\n' и терминирует нулём
//(важно: count=1 в u_read вернёт пустую строку, limit = count-1 = 0!).
//Осталось снять завершающий перевод строки.
//Эхо регулируется флагом TTY_ECHO задачи (для пароля выключаем снаружи).
static void read_line(char *buf, int max_len)
{
    int n = u_read(0, buf, max_len - 1);
    if (n < 0) n = 0;
    if (n > max_len - 1) n = max_len - 1;
    buf[n] = '\0';   //подстраховка: u_read терминирует сам

    int len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
    {
        buf[--len] = '\0';
    }
}

//--- работа с users.cfg ---

//Проверка пары имя/пароль. При успехе возвращает true и заполняет креды
static bool check_user(const char *name, const char *pass,
                       uint32_t *out_uid, uint32_t *out_gid)
{
    cfg_file_t *cfg = cfg_open(USERS_CFG_PATH, FS_OPEN_READ, true);
    if (!cfg)
    {
        printf("\nЛогин: База пользователей не найдена: " USERS_CFG_PATH "\n");
        return false;
    }

    char section[80];
    //Секция пользователя: {user:имя}
    int pos = 0;
    const char *prefix = "user:";
    for (int i = 0; prefix[i] && pos < 70; i++) section[pos++] = prefix[i];
    for (int i = 0; name[i] && pos < 76; i++)   section[pos++] = name[i];
    section[pos] = '\0';

    char salt_hex[SALT_HEX_LEN + 1];
    char hash_hex[SHA256_HEX_SIZE];

    int uid_val = cfg_read_int(cfg, section, "uid", -1);
    int gid_val = cfg_read_int(cfg, section, "gid", -1);
    int got_salt = cfg_read_string(cfg, section, "salt", "", salt_hex, sizeof(salt_hex));
    int got_hash = cfg_read_string(cfg, section, "hash", "", hash_hex, sizeof(hash_hex));
    cfg_close(cfg);

    if (uid_val < 0 || gid_val < 0 || !got_salt || !got_hash ||
        (int)strlen(salt_hex) != SALT_HEX_LEN ||
        (int)strlen(hash_hex) != SHA256_DIGEST_SIZE * 2)
    {
        return false;   //нет такого пользователя или запись повреждена
    }

    //--- salt || password -> SHA-256 -> hex ---
    uint8_t msg[SALT_HEX_LEN / 2 + MAX_INPUT];
    uint32_t msg_len = 0;

    //соль: hex -> байты
    for (int i = 0; i < SALT_HEX_LEN / 2; i++)
    {
        uint8_t hi = 0, lo = 0;
        char ch = salt_hex[i * 2];
        hi = (ch >= '0' && ch <= '9') ? (uint8_t)(ch - '0')
           : (ch >= 'a' && ch <= 'f') ? (uint8_t)(ch - 'a' + 10) : 0;
        ch = salt_hex[i * 2 + 1];
        lo = (ch >= '0' && ch <= '9') ? (uint8_t)(ch - '0')
           : (ch >= 'a' && ch <= 'f') ? (uint8_t)(ch - 'a' + 10) : 0;
        msg[msg_len++] = (uint8_t)((hi << 4) | lo);
    }

    uint32_t pass_len = strlen(pass);
    for (uint32_t i = 0; i < pass_len; i++) msg[msg_len++] = (uint8_t)pass[i];

    uint8_t digest[SHA256_DIGEST_SIZE];
    char calc_hex[SHA256_HEX_SIZE];
    sha256(msg, msg_len, digest);
    sha256_hex(digest, calc_hex);

    //Сравнение без чувствительности к регистру (хэш в конфиге обычно в нижнем)
    bool match = true;
    for (int i = 0; i < SHA256_DIGEST_SIZE * 2; i++)
    {
        char a = calc_hex[i];
        char b = hash_hex[i];
        if (a >= 'A' && a <= 'F') a += 32;
        if (b >= 'A' && b <= 'F') b += 32;
        if (a != b) { match = false; break; }
    }

    if (!match) return false;

    *out_uid = (uint32_t)uid_val;
    *out_gid = (uint32_t)gid_val;
    return true;
}

//Членство в группе superuser из /config/boot/groups.cfg ({group:имя}: members=a,b,c)
static bool is_superuser_member(const char *name)
{
    cfg_file_t *cfg = cfg_open(GROUPS_CFG_PATH, FS_OPEN_READ, true);
    if (!cfg) return false;

    char members[256];
    int got = cfg_read_string(cfg, "group:" SUPERUSER_GROUP, "members", "", members, sizeof(members));
    cfg_close(cfg);
    if (!got) return false;

    //Список через запятую: Ищем точное совпадение элемента с именем
    int name_len = strlen(name);
    int i = 0;
    while (members[i] != '\0')
    {
        //Начало очередного элемента
        while (members[i] == ' ' || members[i] == ',') i++;
        if (members[i] == '\0') break;

        int start = i;
        while (members[i] != '\0' && members[i] != ',') i++;
        int end = i;
        //Отрезаем хвостовые пробелы
        while (end > start && (members[end - 1] == ' ')) end--;

        if (end - start == name_len)
        {
            bool eq = true;
            for (int k = 0; k < name_len; k++)
            {
                if (members[start + k] != name[k]) { eq = false; break; }
            }
            if (eq) return true;
        }
    }
    return false;
}

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    printf("\n");
    printf("Логин Сефет ОС\n");
    printf("По умолчанию устанавливается пользователь user с паролем 123\n");
    printf("-------------\n");

    char name[MAX_INPUT];
    char pass[MAX_INPUT];
    uint32_t uid = 0, gid = 0;
    bool ok = false;

    for (int attempt = 0; attempt < MAX_ATTEMPTS && !ok; attempt++)
    {
        if (attempt > 0) printf("\n");
        printf("Логин: ");
        read_line(name, sizeof(name));

        //Пароль: Эхо выключаем (TTY_ECHO — флаг текущей задачи), ядро рисует
        //только мигающий курсор без глифов
        u_tty_set_flags(0, TTY_ECHO);
        printf("Пароль: ");
        read_line(pass, sizeof(pass));
        u_tty_set_flags(TTY_ECHO, TTY_ECHO);
        printf("\n");

        if (name[0] == '\0') continue;

        if (check_user(name, pass, &uid, &gid))
        {
            ok = true;
        }
        else
        {
            printf("Логин неверен.\n");
        }
    }

    if (!ok)
    {
        printf("\nСлишком много попыток.\n");
        return 1;
    }

    //Членство в superuser определяет флаг su (все проверки прав пропускаются)
    uint32_t su = is_superuser_member(name) ? 1u : 0u;

    if (u_login(uid, gid, su) != 0)
    {
        printf("Логин: SYS_LOGIN отменен (Пользователь уже залогинен).\n");
        return 1;
    }

    printf("Сэнэбти, %s\n", name);
    if (su) printf("(superuser)\n");

    //Короткая пауза, чтобы приветствие успело отрисоваться, и выход:
    //Ядро увидит непустую сессию терминала и запустит shell + автозагрузку
    for (volatile int spin = 0; spin < 4000000; spin++) { }

    return 0;
}
