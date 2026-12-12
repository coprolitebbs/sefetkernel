/*
 * Copyright (C) 2012-2026 SEFETOS by Dmitry H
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

#ifndef SEKHMET_H
#define SEKHMET_H

//Алиасы
#define MAX_ALIASES     64
#define ALIAS_NAME_LEN  32
#define ALIAS_CMD_LEN   128

typedef struct
{
    char name[ALIAS_NAME_LEN];
    char cmd [ALIAS_CMD_LEN];
} alias_t;



#endif
